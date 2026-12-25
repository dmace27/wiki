import Foundation

/// A run of text inside a block: words, a formula, a citation.
struct Inline: Hashable {
  enum Kind: Hashable {
    case text(String)
    case code(String)
    /// LaTeX without its dollar signs. `source` is the text as written.
    case math(String, display: Bool, source: String)
    /// Text that looks like LaTeX but can't be drawn, shown as written.
    case source(String)
    /// `[^PAGE_ID]`, one of the user's source pages.
    case citation(String)
    /// `[^note]`, a footnote the user wrote.
    case note(String)
    case lineBreak
  }
  struct Style: OptionSet, Hashable {
    let rawValue: Int
    static let strong = Style(rawValue: 1), emphasis = Style(rawValue: 2)
    static let struck = Style(rawValue: 4), highlighted = Style(rawValue: 8)
  }
  enum Link: Hashable {
    /// The title in `[[Title]]`.
    case article(String)
    case web(URL)
  }
  var kind: Kind
  var style: Style = []
  var link: Link?
}

/// Reads the markup inside one line or paragraph.
struct InlineParser {
  enum Dialect {
    /// A page of notes as a vision model wrote it. It isn't quite Markdown: only math
    /// and asterisks are markup, and stray LaTeX is pointed out rather than hidden.
    case page
    /// An article, read the way Obsidian reads it.
    case article
  }

  private let text: [Character]
  private let dialect: Dialect
  /// Footnotes defined in the article. Other `[^x]` are plain text.
  private let notes: Set<String>
  private var output: [Inline] = []
  private var plain = ""
  /// Delimiters known to have no partner further on, so a line full of asterisks stays fast.
  private var unmatched: Set<String> = []

  static func parse(_ text: String, _ dialect: Dialect, notes: Set<String> = []) -> [Inline] {
    var parser = InlineParser(text: Array(text), dialect: dialect, notes: notes)
    parser.read(0..<parser.text.count, style: [], link: nil, depth: 0)
    return parser.output
  }

  private init(text: [Character], dialect: Dialect, notes: Set<String>) {
    self.text = text
    self.dialect = dialect
    self.notes = notes
  }

  /// The character at `index`, or a space outside the text.
  private func at(_ index: Int) -> Character { text.indices.contains(index) ? text[index] : " " }
  private func matches(_ string: String, at index: Int) -> Bool {
    text[min(max(index, 0), text.count)...].starts(with: string)
  }
  private func isWord(_ character: Character) -> Bool { character.isLetter || character.isNumber }

  private mutating func flush(_ style: Inline.Style, _ link: Inline.Link?) {
    guard !plain.isEmpty else { return }
    output.append(Inline(kind: .text(plain), style: style, link: link))
    plain = ""
  }

  private mutating func read(_ range: Range<Int>, style: Inline.Style, link: Inline.Link?, depth: Int) {
    var index = range.lowerBound
    func add(_ kind: Inline.Kind, _ parser: inout InlineParser, link other: Inline.Link? = nil) {
      parser.flush(style, link)
      parser.output.append(Inline(kind: kind, style: style, link: other ?? link))
    }

    while index < range.upperBound {
      let character = text[index]

      if character == "\n" {
        add(.lineBreak, &self)
        index += 1
        continue
      }
      if character == "$", let (end, kind) = math(at: index, limit: range.upperBound) {
        add(kind, &self)
        index = end
        continue
      }
      if character == "\\" {
        let next = at(index + 1)
        if dialect == .page {
          if next == "$" || next == "*" {
            plain.append(next)
            index += 2
            continue
          }
          if let (end, kind) = bareMath(at: index, limit: range.upperBound) {
            add(kind, &self)
            index = end
            continue
          }
        } else if index + 1 < range.upperBound, next.isASCII, next.isPunctuation || next.isSymbol {
          plain.append(next)
          index += 2
          continue
        } else if next == "\n" {
          index += 1
          continue
        }
      }

      if dialect == .article {
        if character == "`", let (end, code) = codeSpan(at: index, limit: range.upperBound) {
          add(.code(code), &self)
          index = end
          continue
        }
        if character == "[" || character == "!", link == nil, let end = readLink(at: index, limit: range.upperBound, style: style, depth: depth) {
          index = end
          continue
        }
        if character == "<", let (end, inline) = angle(at: index, limit: range.upperBound) {
          if let inline { add(inline.kind, &self, link: inline.link) }
          index = end
          continue
        }
        if character == "&", let (end, decoded) = entity(at: index) {
          plain.append(decoded)
          index = end
          continue
        }
        if character == "h", link == nil, !isWord(at(index - 1)), let (end, url) = bareURL(at: index, limit: range.upperBound) {
          add(.text(String(text[index..<end])), &self, link: .web(url))
          index = end
          continue
        }
      }

      if "*_~=".contains(character), depth < 12,
        let (width, close, added) = emphasis(at: index, limit: range.upperBound) {
        flush(style, link)
        read((index + width)..<close, style: style.union(added), link: link, depth: depth + 1)
        index = close + width
        continue
      }

      // A run of the same delimiter is one piece; its second asterisk doesn't start anew.
      if "*_~=`".contains(character) {
        repeat { plain.append(character); index += 1 } while index < range.upperBound && text[index] == character
        continue
      }
      plain.append(character)
      index += 1
    }
    flush(style, link)
  }

  // MARK: Math

  /// Math that starts with the dollar sign at `open`, or nil if it is just a dollar sign.
  private func math(at open: Int, limit: Int) -> (Int, Inline.Kind)? {
    let width = at(open + 1) == "$" ? 2 : 1
    let start = open + width
    var close = start
    while close < limit, text[close] != "$" { close += text[close] == "\\" ? 2 : 1 }

    if close < limit, width == 1 || at(close + 1) == "$" {
      let body = String(text[start..<close]), end = close + width
      let isTight = !at(start).isWhitespace && !at(close - 1).isWhitespace && !at(end).isNumber
      let isMath = width == 2 || isTight || (dialect == .page && Self.looksLikeMath(body))
      if isMath, !body.allSatisfy(\.isWhitespace) {
        return (end, .math(body, display: width == 2, source: String(text[open..<end])))
      }
    }
    // A page's missing dollar sign: show the rest as it is, so the user sees what to fix.
    if dialect == .page, start < limit, close >= limit, Self.looksLikeMath(String(text[start..<limit])) {
      return (limit, .source(String(text[open..<limit])))
    }
    if dialect == .page, width == 2 { return (start, .source("$$")) }
    return nil
  }

  private static func looksLikeMath(_ body: String) -> Bool {
    // `\$` is a price and `\*` an asterisk, not LaTeX.
    body.replacingOccurrences(of: "\\$", with: "").replacingOccurrences(of: "\\*", with: "").contains { "\\^_={}".contains($0) }
  }

  /// LaTeX outside dollar signs. `\( \)` and `\[ \]` are math too; the rest is shown as written.
  private func bareMath(at open: Int, limit: Int) -> (Int, Inline.Kind)? {
    for (left, right) in [("\\(", "\\)"), ("\\[", "\\]")] where matches(left, at: open) {
      if let close = find(right, from: open + 2, limit: limit) {
        let body = String(text[(open + 2)..<close])
        return (close + 2, .math(body, display: left == "\\[", source: String(text[open..<(close + 2)])))
      }
    }
    guard at(open + 1).isASCII, at(open + 1).isLetter || "\\[]()".contains(at(open + 1)) else { return nil }
    // The command, its arguments, and its scripts.
    var end = open + 2
    while end < limit, at(end).isASCII, at(end).isLetter, at(open + 1).isLetter { end += 1 }
    if matches("\\begin", at: open), let brace = find("}", from: end, limit: limit) {
      let close = "\\end" + String(text[end...brace])
      if let found = find(close, from: brace, limit: limit) { return (found + close.count, .source(String(text[open..<(found + close.count)]))) }
    }
    while end < limit {
      if text[end] == "{" {
        var depth = 0, cursor = end
        repeat {
          if text[cursor] == "{" { depth += 1 } else if text[cursor] == "}" { depth -= 1 }
          cursor += 1
        } while depth > 0 && cursor < limit
        end = cursor
      } else if "^_".contains(text[end]), end + 1 < limit, !at(end + 1).isWhitespace {
        end += at(end + 1) == "{" ? 1 : 2
      } else {
        break
      }
    }
    return (end, .source(String(text[open..<end])))
  }

  private func find(_ string: String, from start: Int, limit: Int) -> Int? {
    let pattern = Array(string)
    guard start + pattern.count <= limit else { return nil }
    return (start...(limit - pattern.count)).first { text[$0] == pattern[0] && text[$0..<($0 + pattern.count)].elementsEqual(pattern) }
  }

  // MARK: Emphasis

  /// The width of the marker at `open`, where its partner is, and the style between them.
  private mutating func emphasis(at open: Int, limit: Int) -> (Int, Int, Inline.Style)? {
    let marker = text[open]
    if marker != "*" && dialect == .page { return nil }
    guard at(open - 1) != marker else { return nil }
    var run = 0
    while open + run < limit, text[open + run] == marker { run += 1 }
    let style: Inline.Style
    switch (marker, run) {
    case ("*", 1), ("_", 1): style = .emphasis
    case ("*", 2), ("_", 2): style = .strong
    case ("*", 3), ("_", 3): style = [.strong, .emphasis]
    case ("~", 2): style = .struck
    case ("=", 2): style = .highlighted
    default: return nil
    }
    // `a*b*c` on a page is a product. `snake_case` isn't emphasis anywhere.
    let needsWordEdge = marker == "_" || dialect == .page
    guard !at(open + run).isWhitespace, !(needsWordEdge && isWord(at(open - 1))) else { return nil }
    let name = String(repeating: marker, count: run)
    guard !unmatched.contains(name) else { return nil }

    var index = open + run
    while index < limit {
      switch text[index] {
      case "\\": index += 2; continue
      case "$": if let (end, _) = math(at: index, limit: limit) { index = end; continue }
      case "`" where dialect == .article: if let (end, _) = codeSpan(at: index, limit: limit) { index = end; continue }
      case marker:
        var width = 0
        while index + width < limit, text[index + width] == marker { width += 1 }
        let closes = !at(index - 1).isWhitespace && !(needsWordEdge && isWord(at(index + width)))
        if width == run, closes { return (run, index, style) }
        // `**bold *both***` closes two at once; the outer one takes the last.
        if width > run, closes, marker == "*", dialect == .article { return (run, index + width - run, style) }
        index += width
        continue
      default: break
      }
      index += 1
    }
    if limit == text.count { unmatched.insert(name) }
    return nil
  }

  // MARK: Obsidian and Markdown extras

  private func codeSpan(at open: Int, limit: Int) -> (Int, String)? {
    var width = 0
    while open + width < limit, text[open + width] == "`" { width += 1 }
    var index = open + width
    while index < limit {
      guard text[index] == "`" else { index += 1; continue }
      var run = 0
      while index + run < limit, text[index + run] == "`" { run += 1 }
      if run == width {
        var code = String(text[(open + width)..<index]).replacingOccurrences(of: "\n", with: " ")
        if code.count > 2, code.hasPrefix(" "), code.hasSuffix(" ") { code = String(code.dropFirst().dropLast()) }
        return (index + run, code)
      }
      index += run
    }
    return nil
  }

  /// `[[Title|words]]`, `[words](url)`, `[^note]`, and the image forms of the first two.
  private mutating func readLink(at open: Int, limit: Int, style: Inline.Style, depth: Int) -> Int? {
    let isImage = text[open] == "!"
    let start = isImage ? open + 1 : open
    guard at(start) == "[", start < limit else { return nil }

    if at(start + 1) == "[" {
      guard let close = find("]]", from: start + 2, limit: limit) else { return nil }
      let body = String(text[(start + 2)..<close]).replacingOccurrences(of: "\\|", with: "|")
      guard !body.contains("\n"), !body.contains("[") else { return nil }
      let parts = body.split(separator: "|", maxSplits: 1, omittingEmptySubsequences: false).map(String.init)
      let title = parts[0].split(separator: "#", omittingEmptySubsequences: false).first.map { $0.trimmingCharacters(in: .whitespaces) } ?? ""
      let words = parts.count > 1 && !parts[1].isEmpty ? parts[1] : parts[0]
      guard !words.isEmpty else { return nil }
      flush(style, nil)
      // `[[#Heading]]` points into this article, so there is no other one to open.
      output.append(Inline(kind: .text(words), style: style, link: title.isEmpty ? nil : .article(title)))
      return close + 2
    }

    if at(start + 1) == "^", !isImage {
      guard let close = find("]", from: start + 2, limit: limit), close > start + 2 else { return nil }
      let id = String(text[(start + 2)..<close])
      guard !id.contains(where: \.isWhitespace) else { return nil }
      let kind: Inline.Kind
      if MarkdownDocument.isPage(id) { kind = .citation(id) } else if notes.contains(id) { kind = .note(id) } else { return nil }
      flush(style, nil)
      output.append(Inline(kind: kind, style: style))
      return close + 1
    }

    // The matching bracket, then an address in parentheses.
    var level = 0, close = start
    while close < limit {
      if text[close] == "\\" { close += 2; continue }
      if text[close] == "[" { level += 1 } else if text[close] == "]" { level -= 1 }
      if level == 0 { break }
      close += 1
    }
    guard close < limit, at(close + 1) == "(", let end = find(")", from: close + 2, limit: limit) else { return nil }
    let address = String(text[(close + 2)..<end]).split(separator: " ").first.map(String.init) ?? ""
    let url = URL(string: address.trimmingCharacters(in: CharacterSet(charactersIn: "<>")))
    flush(style, nil)
    // Only web links open. A path into the vault has no window here.
    let link = url.flatMap { Self.isWeb($0) ? Inline.Link.web($0) : nil }
    if close == start + 1 {
      output.append(Inline(kind: .text(address), style: style, link: link))
    } else {
      read((start + 1)..<close, style: style, link: link, depth: depth + 1)
    }
    return end + 1
  }

  static func isWeb(_ url: URL) -> Bool { ["http", "https", "mailto"].contains(url.scheme?.lowercased() ?? "") }

  /// `<https://...>` and `<br>`. Other tags stay visible.
  private func angle(at open: Int, limit: Int) -> (Int, Inline?)? {
    guard let close = find(">", from: open + 1, limit: limit) else { return nil }
    let body = String(text[(open + 1)..<close])
    if ["br", "br/", "br /"].contains(body.lowercased()) { return (close + 1, Inline(kind: .lineBreak)) }
    if !body.contains(" "), let url = URL(string: body), Self.isWeb(url) {
      return (close + 1, Inline(kind: .text(body), link: .web(url)))
    }
    return nil
  }

  private func entity(at open: Int) -> (Int, Character)? {
    for (name, character) in ["&amp;": "&", "&lt;": "<", "&gt;": ">", "&quot;": "\"", "&#39;": "'", "&nbsp;": "\u{A0}"] as [String: Character]
    where matches(name, at: open) { return (open + name.count, character) }
    return nil
  }

  private func bareURL(at open: Int, limit: Int) -> (Int, URL)? {
    guard matches("http://", at: open) || matches("https://", at: open) else { return nil }
    var end = open
    while end < limit, !text[end].isWhitespace, !"<>[]\"".contains(text[end]) { end += 1 }
    while end > open, ".,;:!?)'*_".contains(text[end - 1]) { end -= 1 }
    return URL(string: String(text[open..<end])).map { (end, $0) }
  }
}
