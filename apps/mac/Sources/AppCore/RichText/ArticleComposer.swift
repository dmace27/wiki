import AppKit

/// What the layout manager draws behind some words.
enum Decoration: Hashable { case code, highlight, added }

/// What it draws behind or beside a whole block.
struct BlockDecoration: Hashable {
  enum Shape: Hashable { case none, code, rule, tableRow, footnotes }
  var shape = Shape.none
  /// Where the block's text starts.
  var indent: CGFloat = 0
  /// How wide a table is, for the lines between its rows.
  var width: CGFloat = 0
  var quote = 0
  /// The whole block was added.
  var isAdded = false
  /// Something in the block changed, which a bar in the margin says without color.
  var isChanged = false
  /// Tells two similar blocks in a row apart.
  var index = 0
  var isDrawn: Bool { shape != .none || quote > 0 || isAdded || isChanged }
}

extension NSAttributedString.Key {
  static let block = NSAttributedString.Key("kc.block")
}

/// An article as styled text, ready to show.
struct ComposedArticle {
  let text: NSAttributedString
  /// Page IDs in the order they are numbered.
  let citations: [String]
}

/// Sets an article's blocks in type, following the reading style in DESIGN.md.
struct ArticleComposer {
  static let size: CGFloat = 16
  static let lineHeight = (size * 1.55).rounded()
  /// Sixty-eight characters of ordinary English.
  static let measure: CGFloat = {
    let sample = "Two events are independent when knowing that one happened tells you nothing about the other, so the chances simply multiply. "
    let width = NSAttributedString(string: sample, attributes: [.font: Theme.figtree(size, weight: 400)]).size().width
    return (width / CGFloat(sample.count) * 68).rounded()
  }()
  private static let listIndent: CGFloat = 24
  private static let quoteIndent: CGFloat = 16

  private let text = NSMutableAttributedString()
  private var numbers: [String: String] = [:]
  private var sourceNames: [String: String]

  /// - Parameter before: an earlier version, to show what changed since.
  static func compose(_ markdown: String, comparedTo before: String? = nil, showsTitle: Bool = true) -> ComposedArticle {
    // The header only shows one title. A comparison needs both.
    let includeTitle = showsTitle || before != nil
    let document = MarkdownDocument(markdown, showsTitle: includeTitle)
    let old = before.map { MarkdownDocument($0, showsTitle: includeTitle) }
    var composer = ArticleComposer(document, old: old)
    if let old {
      var parts = ArticleDiff(from: old.blocks, to: document.blocks).parts
      if old.hiddenSource != document.hiddenSource {
        let previous = old.hiddenSource.map { Block(kind: .code($0)) }
        let current = document.hiddenSource.map { Block(kind: .code($0)) }
        parts += ArticleDiff(from: previous, to: current).parts.filter(\.isChanged)
      }
      // Identical labels can point somewhere else, including local paths
      // discarded by the inline parser. Keep those destinations inspectable.
      if let before {
        func linkLines(_ source: String) -> [Block] {
          source.components(separatedBy: "\n")
            .filter { $0.contains("](") || $0.contains("[[") }
            .map { Block(kind: .code($0)) }
        }
        parts += ArticleDiff(from: linkLines(before), to: linkLines(markdown)).parts.filter(\.isChanged)
      }
      composer.append(parts)
    } else {
      composer.append(document.blocks.map { ArticleDiff.Part(block: $0, change: .same, runs: []) })
    }
    return ComposedArticle(text: composer.text, citations: document.citations)
  }

  private init(_ document: MarkdownDocument, old: MarkdownDocument?) {
    sourceNames = (old?.sourceNames ?? [:]).merging(document.sourceNames) { $1 }
    // Pages only the earlier version cited are numbered after the current ones.
    for id in document.citations + (old?.citations ?? []) where numbers[id] == nil { numbers[id] = "\(numbers.count + 1)" }
    let letters = "abcdefghijklmnopqrstuvwxyz".map(String.init)
    for id in document.notes + (old?.notes ?? []) where numbers["note " + id] == nil {
      let count = numbers.keys.count { $0.hasPrefix("note ") }
      numbers["note " + id] = letters[count % 26] + (count >= 26 ? "\(count / 26)" : "")
    }
  }

  // MARK: Blocks

  private mutating func append(_ parts: [ArticleDiff.Part]) {
    for (index, part) in parts.enumerated() {
      let start = text.length
      let block = part.block
      let left = CGFloat(block.indent) * Self.listIndent + CGFloat(block.quote) * Self.quoteIndent
      let paragraph = NSMutableParagraphStyle()
      paragraph.minimumLineHeight = Self.lineHeight
      paragraph.firstLineHeadIndent = left
      paragraph.headIndent = left
      paragraph.lineBreakStrategy = .pushOut
      paragraph.paragraphSpacing = parts[safe: index + 1].map { Self.gap(from: block, to: $0.block) } ?? 0
      var decoration = BlockDecoration(indent: left, quote: block.quote, isAdded: part.change == .added, isChanged: part.isChanged, index: index)
      var composer = InlineComposer(size: Self.size, numbers: numbers, sourceNames: sourceNames, isRemoved: part.change == .removed)

      switch block.kind {
      case .title:
        composer = resized(composer, 26, weight: 800)
        paragraph.minimumLineHeight = 32
        append(part, composer)
        text.addAttribute(.kern, value: -0.5, range: range(from: start))
      case .heading(let level):
        composer = resized(composer, level < 4 ? 16 : 14, weight: level < 3 ? 700 : 600)
        paragraph.minimumLineHeight = 22
        append(part, composer)
      case .paragraph: append(part, composer)
      case .item(let marker):
        paragraph.headIndent = left + Self.listIndent
        paragraph.tabStops = [NSTextTab(textAlignment: .left, location: left + Self.listIndent)]
        append(marker, composer)
        append(part, composer)
      case .code(let code):
        decoration.shape = .code
        paragraph.firstLineHeadIndent = left + Theme.md
        paragraph.headIndent = left + Theme.md
        paragraph.tailIndent = -Theme.md
        paragraph.minimumLineHeight = 20
        // Clear space inside the box, which the layout manager draws around the text.
        paragraph.paragraphSpacingBefore = Theme.sm
        paragraph.paragraphSpacing += Theme.sm
        var style = composer.attributes([])
        style[.font] = NSFont.monospacedSystemFont(ofSize: 13.5, weight: .regular)
        text.append(NSAttributedString(string: code.replacingOccurrences(of: "\n", with: "\u{2028}"), attributes: style))
      case .math(let latex):
        paragraph.alignment = .center
        composer.append(math: latex, display: true, source: "$$" + latex + "$$", to: text)
      case .table(let rows, let source):
        append(rows, source: source, composer, paragraph: paragraph, decoration: decoration)
        continue
      case .rule:
        decoration.shape = .rule
        text.append(NSAttributedString(string: "\u{2060}", attributes: composer.attributes([])))
      case .note(let id):
        if case .note = parts[safe: index - 1]?.block.kind {} else { decoration.shape = .footnotes }
        composer = resized(composer, 14, weight: 400)
        paragraph.minimumLineHeight = 21
        paragraph.headIndent = Self.listIndent
        paragraph.tabStops = [NSTextTab(textAlignment: .left, location: Self.listIndent)]
        var label = composer.attributes([])
        label[.foregroundColor] = Theme.muted
        label[.footnote] = id
        text.append(NSAttributedString(string: (numbers["note " + id] ?? "") + "\t", attributes: label))
        append(part, composer)
      }
      finish(from: start, paragraph, decoration)
    }
    // The last paragraph's end would add an empty line.
    if text.length > 0 { text.deleteCharacters(in: NSRange(location: text.length - 1, length: 1)) }
  }

  private func resized(_ composer: InlineComposer, _ size: CGFloat, weight: CGFloat) -> InlineComposer {
    var resized = InlineComposer(size: size, weight: weight, numbers: numbers, sourceNames: sourceNames)
    resized.isRemoved = composer.isRemoved
    return resized
  }

  private func range(from start: Int) -> NSRange { NSRange(location: start, length: text.length - start) }

  private func finish(from start: Int, _ paragraph: NSParagraphStyle, _ decoration: BlockDecoration) {
    text.append(NSAttributedString(string: "\n", attributes: [.font: Fonts.figtree(Self.size, weight: 400)]))
    text.addAttributes([.paragraphStyle: paragraph.copy(), .block: decoration], range: range(from: start))
  }

  /// A block's words, or its words with changes marked.
  private func append(_ part: ArticleDiff.Part, _ composer: InlineComposer) {
    guard !part.runs.isEmpty else { return composer.append(part.block.inlines, to: text) }
    for run in part.runs {
      var composer = composer
      composer.isRemoved = run.change == .removed
      let start = text.length
      composer.append(run.inlines, to: text)
      if run.change == .added { text.addAttribute(.decoration, value: Decoration.added, range: range(from: start)) }
    }
  }

  private func append(_ marker: Block.Marker, _ composer: InlineComposer) {
    var style = composer.attributes([])
    style[.strikethroughStyle] = nil
    style[.foregroundColor] = Theme.muted
    let sign: String
    switch marker {
    case .bullet: sign = "•"
    case .number(let number): sign = "\(number)."
    case .task(let done): sign = done ? "☑" : "☐"
    }
    text.append(NSAttributedString(string: sign + "\t", attributes: style))
  }

  /// Rows with tab stops as wide as the widest cells. A table too wide for the
  /// column is shown as typed, which stays readable and loses nothing.
  private func append(
    _ rows: [[[Inline]]], source: String, _ composer: InlineComposer, paragraph: NSMutableParagraphStyle, decoration: BlockDecoration
  ) {
    let columns = rows.map(\.count).max() ?? 0
    var cells: [[NSAttributedString]] = []
    for (index, row) in rows.enumerated() {
      let style = resized(composer, Self.size, weight: index == 0 ? 600 : 400)
      cells.append(row.map { inlines in
        let cell = NSMutableAttributedString()
        style.append(inlines, to: cell)
        return cell
      })
    }
    let widths = (0..<columns).map { column in cells.compactMap { $0[safe: column]?.size().width }.max() ?? 0 }
    let left = paragraph.headIndent
    guard left + widths.reduce(0, +) + CGFloat(max(columns - 1, 0)) * Theme.xl <= Self.measure else {
      let start = text.length
      var style = composer.attributes([])
      style[.font] = NSFont.monospacedSystemFont(ofSize: 13, weight: .regular)
      text.append(NSAttributedString(string: source.replacingOccurrences(of: "\n", with: "\u{2028}"), attributes: style))
      return finish(from: start, paragraph, decoration)
    }
    var stop = left
    paragraph.tabStops = widths.dropLast().map { stop += $0 + Theme.xl; return NSTextTab(textAlignment: .left, location: stop) }
    for (index, row) in cells.enumerated() {
      let start = text.length
      for (column, cell) in row.enumerated() {
        if column > 0 { text.append(NSAttributedString(string: "\t", attributes: composer.attributes([]))) }
        text.append(cell)
      }
      let style = paragraph.mutableCopy() as! NSMutableParagraphStyle
      if index < cells.count - 1 { style.paragraphSpacing = Theme.sm }
      var decoration = decoration
      decoration.shape = index < cells.count - 1 ? .tableRow : .none
      decoration.width = stop + (widths.last ?? 0) - left
      decoration.index = decoration.index * 1000 + index
      finish(from: start, style, decoration)
    }
  }

  /// The space between two blocks. A heading sits close to what it introduces.
  private static func gap(from first: Block, to second: Block) -> CGFloat {
    switch (first.kind, second.kind) {
    case (.title, _): return 16
    case (.heading, .heading): return 10
    case (.heading, _): return 4
    case (_, .heading(let level)): return level < 3 ? 28 : 20
    case (.note, .note): return 4
    case (_, .note): return Theme.xxl
    case (.item, .item): return 6
    case (.rule, _), (_, .rule): return Theme.sm
    case (.math, _), (_, .math), (.code, _), (_, .code), (.table, _), (_, .table): return Theme.lg
    default: return Theme.md
    }
  }
}

extension NSAttributedString.Key {
  /// Marks the start of a footnote's text, so its letter can scroll there.
  static let footnote = NSAttributedString.Key("kc.footnote")
}
