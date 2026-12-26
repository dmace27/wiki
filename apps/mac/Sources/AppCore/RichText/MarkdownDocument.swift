import Foundation

/// One paragraph-like part of an article.
struct Block: Hashable {
  enum Marker: Hashable { case bullet, number(Int), task(done: Bool) }
  enum Kind: Hashable {
    case title
    case heading(Int)
    case paragraph
    case item(Marker)
    case code(String)
    /// `$$...$$` on lines of its own.
    case math(String)
    case table([[[Inline]]], source: String)
    case rule
    /// The text of a footnote the user wrote.
    case note(String)
  }
  var kind: Kind
  var inlines: [Inline] = []
  /// How far the block is inside lists.
  var indent = 0
  /// How far the block is inside quotes.
  var quote = 0
}

/// An article as it should be read: without frontmatter, ownership comments, the
/// list of sources, or headings that lead nowhere.
struct MarkdownDocument {
  /// Keep non-rendered source available only for comparing revisions.
  private(set) var hiddenSource: [String] = []
  private(set) var blocks: [Block] = []
  /// Page IDs in the order the article first cites them.
  private(set) var citations: [String] = []
  /// Footnotes the user wrote, in the order they are used.
  private(set) var notes: [String] = []
  /// What the Sources section calls each page, such as "Probability week 8.pdf, p. 3".
  private(set) var sourceNames: [String: String] = [:]

  /// Page IDs look like `pg_01J...`. Every other footnote belongs to the user.
  static func isPage(_ id: String) -> Bool { id.hasPrefix("pg_") }

  init(_ markdown: String, showsTitle: Bool = true) {
    var text = markdown.replacingOccurrences(of: "\r\n", with: "\n")
    let original = text
    let title = Self.removeFrontmatter(from: &text)
    if text != original { hiddenSource.append(String(original.dropLast(text.count))) }
    var lines = Self.removeComments(from: text.components(separatedBy: "\n"), hidden: &hiddenSource)
    let definitions = Self.removeDefinitions(from: &lines)
    for (id, words) in definitions where Self.isPage(id) {
      sourceNames[id] = InlineParser.parse(words, .article).map(\.words).joined()
    }

    let noteIDs = Set(definitions.keys.filter { !Self.isPage($0) })
    var parser = BlockParser(lines: lines, notes: noteIDs)
    blocks = parser.parse()
    if let first = blocks.firstIndex(where: { $0.kind == .heading(1) }) {
      blocks[first].kind = .title
    } else if let title {
      blocks.insert(Block(kind: .title, inlines: [Inline(kind: .text(title))]), at: 0)
    }
    if !showsTitle { blocks.removeAll { $0.kind == .title } }
    removeEmptySections()

    for inline in blocks.flatMap(\.allInlines) {
      if case .citation(let id) = inline.kind, !citations.contains(id) { citations.append(id) }
      if case .note(let id) = inline.kind, !notes.contains(id) { notes.append(id) }
    }
    for id in notes {
      blocks.append(Block(kind: .note(id), inlines: InlineParser.parse(definitions[id] ?? "", .article)))
    }
  }

  // MARK: Parts that aren't shown

  /// Removes the YAML block at the top and returns its title.
  private static func removeFrontmatter(from text: inout String) -> String? {
    guard text.hasPrefix("---\n"), let end = text.range(of: "\n---", range: text.index(text.startIndex, offsetBy: 3)..<text.endIndex),
      end.upperBound == text.endIndex || text[end.upperBound] == "\n"
    else { return nil }
    let yaml = text[..<end.lowerBound]
    text = String(text[end.upperBound...])
    guard let line = yaml.split(separator: "\n").first(where: { $0.hasPrefix("title:") }) else { return nil }
    let value = line.dropFirst(6).trimmingCharacters(in: .whitespaces)
    // The writer quotes titles as JSON strings.
    let decoded = (try? JSONSerialization.jsonObject(with: Data(value.utf8), options: .fragmentsAllowed)) as? String
    return (decoded ?? value).isEmpty ? nil : decoded ?? value
  }

  /// Removes `<!-- -->`, which holds the ownership markers, and Obsidian's `%% %%`. Code keeps both.
  private static func removeComments(from lines: [String], hidden: inout [String]) -> [String] {
    var output: [String] = []
    var fence: String?, closing: String?
    for line in lines {
      if closing == nil, let mark = BlockParser.fence(line) {
        if fence == nil { fence = mark } else if mark.hasPrefix(fence!) { fence = nil }
      }
      guard fence == nil, closing != nil || line.contains("<!--") || line.contains("%%") else {
        output.append(line)
        continue
      }
      var rest = Substring(line), visible = ""
      while !rest.isEmpty {
        if let mark = closing {
          guard let end = rest.range(of: mark) else {
            hidden[hidden.count - 1] += String(rest) + "\n"
            break
          }
          hidden[hidden.count - 1] += String(rest[..<end.upperBound])
          rest = rest[end.upperBound...]
          closing = nil
        } else {
          let html = Self.unescaped("<!--", in: rest), obsidian = Self.unescaped("%%", in: rest)
          guard let start = [html, obsidian].compactMap({ $0 }).min(by: { $0.lowerBound < $1.lowerBound }) else {
            visible += rest
            break
          }
          visible += rest[..<start.lowerBound]
          rest = rest[start.upperBound...]
          hidden.append(String(rest.base[start]))
          closing = start == html ? "-->" : "%%"
        }
      }
      output.append(visible)
    }
    return output
  }

  /// The first `mark` without a backslash before it, which the writer puts there to show it as text.
  private static func unescaped(_ mark: String, in text: Substring) -> Range<Substring.Index>? {
    var start = text.startIndex
    while let found = text.range(of: mark, range: start..<text.endIndex) {
      if text[..<found.lowerBound].reversed().prefix(while: { $0 == "\\" }).count % 2 == 0 { return found }
      start = found.upperBound
    }
    return nil
  }

  /// Removes `[^id]: ...` lines, with their indented continuations.
  private static func removeDefinitions(from lines: inout [String]) -> [String: String] {
    var found: [String: String] = [:]
    var kept: [String] = []
    var fence: String?, current: String?
    for line in lines {
      if let mark = BlockParser.fence(line) {
        if fence == nil { fence = mark } else if mark.hasPrefix(fence!) { fence = nil }
      }
      if fence == nil, line.contains("[^"), let match = line.prefixMatch(of: #/\ {0,3}\[\^([^\]\s]+)\]:\s*/#) {
        let id = String(match.1)
        // The first definition counts, as in Obsidian.
        if found[id] == nil { found[id] = String(line[match.range.upperBound...]) }
        current = id
      } else if let id = current, line.hasPrefix("    ") || line.hasPrefix("\t") {
        found[id]! += "\n" + line.trimmingCharacters(in: .whitespaces)
      } else {
        current = nil
        kept.append(line)
      }
    }
    lines = kept
    return found
  }

  /// "Sources" is empty once its definitions are gone, and "Related concepts" can be written empty.
  private mutating func removeEmptySections() {
    blocks = blocks.indices.filter { index in
      guard case .heading(let level) = blocks[index].kind else { return true }
      let words = blocks[index].inlines.map(\.words).joined().lowercased()
      guard words == "sources" || words == "related concepts" else { return true }
      guard index + 1 < blocks.count else { return false }
      if case .heading(let next) = blocks[index + 1].kind { return next > level }
      return true
    }.map { blocks[$0] }
  }
}

extension Inline {
  /// The readable text, without markup.
  var words: String {
    switch kind {
    case .text(let text), .code(let text), .source(let text): return text
    case .math(_, _, let source): return source
    case .lineBreak: return " "
    case .citation, .note: return ""
    }
  }
}

extension Block {
  var allInlines: [Inline] {
    if case .table(let rows, _) = kind { return rows.flatMap { $0.flatMap { $0 } } }
    return inlines
  }
}

/// Splits lines into blocks. It covers what the writer produces and the Markdown
/// people type in Obsidian; anything it doesn't know stays visible as text.
private struct BlockParser {
  let lines: [String]
  let notes: Set<String>
  var quote = 0
  private var index = 0
  private var blocks: [Block] = []
  /// Where the text of each open list item starts, outermost first.
  private var lists: [Int] = []
  private var paragraph: [String] = []
  private var paragraphIndent = 0

  init(lines: [String], notes: Set<String>, quote: Int = 0) {
    self.lines = lines
    self.notes = notes
    self.quote = quote
  }

  /// The run of backticks or tildes that opens or closes a code block.
  static func fence(_ line: String) -> String? {
    let trimmed = line.drop { $0 == " " }
    guard let mark = trimmed.first, mark == "`" || mark == "~" else { return nil }
    let run = trimmed.prefix { $0 == mark }
    return run.count >= 3 && !trimmed.dropFirst(run.count).contains("`") ? String(run) : nil
  }

  private func inlines(_ text: String) -> [Inline] { InlineParser.parse(text, .article, notes: notes) }

  private mutating func add(_ kind: Block.Kind, _ text: String = "", indent: Int? = nil) {
    blocks.append(Block(kind: kind, inlines: text.isEmpty ? [] : inlines(text), indent: indent ?? lists.count, quote: quote))
  }

  private mutating func endParagraph() {
    guard !paragraph.isEmpty else { return }
    let text = paragraph.map { $0.trimmingCharacters(in: .whitespaces) }.joined(separator: "\n")
    paragraph = []
    // The first paragraph of an item is the item itself.
    if let last = blocks.last, case .item = last.kind, last.inlines.isEmpty, last.indent == paragraphIndent, last.quote == quote {
      blocks[blocks.count - 1].inlines = inlines(text)
    } else {
      add(.paragraph, text, indent: paragraphIndent)
    }
  }

  mutating func parse() -> [Block] {
    var afterBlank = true
    var last = -1
    while index < lines.count {
      // Every turn must read a line. If one ever doesn't, show the line as text instead of hanging.
      if index == last {
        paragraph.append(lines[index])
        index += 1
        continue
      }
      last = index
      let line = lines[index].replacingOccurrences(of: "\t", with: "    ")
      let trimmed = line.trimmingCharacters(in: .whitespaces)
      let indent = line.prefix { $0 == " " }.count
      if trimmed.isEmpty {
        endParagraph()
        afterBlank = true
        index += 1
        continue
      }
      let item = Self.item(trimmed)
      let wasInList = !lists.isEmpty
      // Less indented text after a blank line, or a new block, leaves the list.
      if paragraph.isEmpty || item != nil {
        while let start = lists.last, indent < start, afterBlank || item != nil || Self.startsBlock(trimmed) { lists.removeLast() }
      }
      defer { afterBlank = false }

      if let mark = Self.fence(line) {
        endParagraph()
        readCode(until: mark, indent: indent)
      } else if trimmed.hasPrefix("$$"), readMath(trimmed) {
        continue
      } else if trimmed.hasPrefix(">") {
        endParagraph()
        readQuote()
      } else if let match = trimmed.wholeMatch(of: #/(#{1,6})(?:\s+(.*?))?(?:\s+#+)?/#) {
        endParagraph()
        add(.heading(match.1.count), String(match.2 ?? ""))
        index += 1
      } else if !paragraph.isEmpty, indent < 4, trimmed.allSatisfy({ $0 == "=" }) || (trimmed.count > 1 && trimmed.allSatisfy { $0 == "-" }) {
        // The underlined form of a heading.
        let text = paragraph.joined(separator: " ")
        paragraph = []
        add(.heading(trimmed.hasPrefix("=") ? 1 : 2), text)
        index += 1
      } else if Self.isRule(trimmed) {
        endParagraph()
        add(.rule)
        index += 1
      } else if let item, paragraph.isEmpty || !Self.isNumberOtherThanOne(item.marker) || wasInList {
        endParagraph()
        add(.item(number(item.marker)))
        lists.append(indent + item.width)
        paragraphIndent = lists.count - 1
        index += 1
        if !item.text.isEmpty { paragraph = [item.text] }
      } else if trimmed.contains("|"), index + 1 < lines.count, Self.isTableRule(lines[index + 1]) {
        endParagraph()
        readTable()
      } else if indent >= 4 + (lists.last ?? 0), paragraph.isEmpty {
        readIndentedCode(from: 4 + (lists.last ?? 0))
      } else {
        if paragraph.isEmpty { paragraphIndent = lists.count }
        paragraph.append(trimmed)
        index += 1
      }
    }
    endParagraph()
    return blocks
  }

  // MARK: Lists

  private static func item(_ line: String) -> (marker: Block.Marker, width: Int, text: String)? {
    guard let first = line.first else { return nil }
    if "-*+".contains(first), !isRule(line) {
      guard line.count == 1 || line.dropFirst().first == " " else { return nil }
      let text = line.dropFirst().trimmingCharacters(in: .whitespaces)
      if let match = text.prefixMatch(of: #/\[([ xX])\] /#) {
        return (.task(done: match.1 != " "), 2, String(text[match.range.upperBound...]))
      }
      return (.bullet, 2, text)
    }
    guard first.isNumber, let match = line.prefixMatch(of: #/([0-9]{1,9})[.)](?: +|$)/#), let number = Int(match.1) else { return nil }
    return (.number(number), match.0.count, String(line[match.range.upperBound...]))
  }

  /// "1968. A good year" inside a paragraph isn't a list.
  private static func isNumberOtherThanOne(_ marker: Block.Marker) -> Bool {
    if case .number(let number) = marker { return number != 1 }
    return false
  }

  /// Numbered items count up from the first, whatever the source says.
  private func number(_ marker: Block.Marker) -> Block.Marker {
    guard case .number = marker else { return marker }
    for block in blocks.reversed() {
      if block.indent > lists.count { continue }
      if block.indent == lists.count, case .item(.number(let last)) = block.kind { return .number(last + 1) }
      break
    }
    return marker
  }

  private static func startsBlock(_ line: String) -> Bool { line.hasPrefix("#") || line.hasPrefix(">") || fence(line) != nil }

  private static func isRule(_ line: String) -> Bool {
    guard let mark = line.first, "-*_".contains(mark) else { return false }
    return line.filter { $0 == mark }.count >= 3 && line.allSatisfy { $0 == mark || $0 == " " }
  }

  // MARK: Blocks of several lines

  private mutating func readCode(until mark: String, indent: Int) {
    index += 1
    var code: [Substring] = []
    while index < lines.count {
      let line = lines[index]
      index += 1
      if let end = Self.fence(line), end.hasPrefix(mark), line.trimmingCharacters(in: .whitespaces) == end { break }
      code.append(line.dropFirst(min(indent, line.prefix { $0 == " " }.count)))
    }
    add(.code(code.joined(separator: "\n")))
  }

  private mutating func readIndentedCode(from indent: Int) {
    var code: [String] = []
    while index < lines.count {
      let line = lines[index].replacingOccurrences(of: "\t", with: "    ")
      let isBlank = line.allSatisfy(\.isWhitespace)
      guard isBlank || line.prefix(while: { $0 == " " }).count >= indent else { break }
      code.append(String(line.dropFirst(indent)))
      index += 1
    }
    while code.last?.allSatisfy(\.isWhitespace) == true { code.removeLast() }
    add(.code(code.joined(separator: "\n")))
  }

  /// `$$ ... $$` that starts a line and has nothing after it. Otherwise it is part of a paragraph.
  private mutating func readMath(_ first: String) -> Bool {
    var body: [String] = []
    for end in index..<lines.count {
      let line = end == index ? String(first.dropFirst(2)) : lines[end].trimmingCharacters(in: .whitespaces)
      if line.isEmpty && end > index && body.allSatisfy(\.isEmpty) == false && lines[end].isEmpty { return false }
      if let close = line.range(of: "$$") {
        guard line[close.upperBound...].allSatisfy(\.isWhitespace) else { return false }
        body.append(String(line[..<close.lowerBound]))
        let latex = body.joined(separator: "\n").trimmingCharacters(in: .whitespacesAndNewlines)
        guard !latex.isEmpty else { return false }
        endParagraph()
        add(.math(latex))
        index = end + 1
        return true
      }
      body.append(line)
    }
    return false
  }

  private mutating func readQuote() {
    var inner: [String] = []
    while index < lines.count {
      // Trimmed the same way as in `parse`, or a quote after a tab would never be read.
      let line = lines[index].trimmingCharacters(in: .whitespaces)
      guard line.hasPrefix(">") else { break }
      let rest = line.dropFirst()
      inner.append(String(rest.hasPrefix(" ") ? rest.dropFirst() : rest))
      index += 1
    }
    // An Obsidian callout: `> [!note] Title`.
    if let match = inner.first?.prefixMatch(of: #/\[!([A-Za-z-]+)\][+-]?\s*/#) {
      let title = inner[0][match.range.upperBound...]
      inner[0] = "**\(title.isEmpty ? match.1.capitalized : String(title))**"
      inner.insert("", at: 1)
    }
    guard quote < 8 else { return add(.paragraph, inner.joined(separator: "\n")) }
    var parser = BlockParser(lines: inner, notes: notes, quote: quote + 1)
    blocks += parser.parse().map { var block = $0; block.indent += lists.count; return block }
  }

  private static func isTableRule(_ line: String) -> Bool {
    line.contains("-") && line.contains("|") && line.allSatisfy { "|-: \t".contains($0) }
  }

  private mutating func readTable() {
    let start = index
    var rows: [[[Inline]]] = []
    while index < lines.count, lines[index].contains("|") {
      if index != start + 1 { rows.append(Self.cells(lines[index]).map(inlines)) }
      index += 1
    }
    let width = rows[0].count
    rows = rows.map { Array(($0 + Array(repeating: [], count: max(0, width - $0.count))).prefix(max(width, $0.count))) }
    add(.table(rows, source: lines[start..<index].joined(separator: "\n")))
  }

  private static func cells(_ line: String) -> [String] {
    var cells = [""]
    var isEscaped = false, isMath = false
    for character in line.trimmingCharacters(in: .whitespaces) {
      if character == "$" && !isEscaped { isMath.toggle() }
      if character == "|" && !isEscaped && !isMath {
        cells.append("")
      } else {
        cells[cells.count - 1].append(character)
      }
      isEscaped = character == "\\" && !isEscaped
    }
    if cells.first?.allSatisfy(\.isWhitespace) == true { cells.removeFirst() }
    if cells.last?.allSatisfy(\.isWhitespace) == true { cells.removeLast() }
    return cells.map { $0.trimmingCharacters(in: .whitespaces) }
  }
}
