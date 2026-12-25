import AppKit
import SwiftUI

/// Turns notes and article Markdown into styled text with drawn math.
enum RichText {
  /// One line of a page's text: plain text, `$...$` math, and simple emphasis.
  /// Invalid LaTeX stays visible as its source.
  static func line(_ source: String, size: CGFloat = 15) -> NSAttributedString {
    let (marker, weight, words) = shape(of: source)
    let inlines = InlineParser.parse(words, .page)
    // A line that is only math gets full-size fractions, which are easier to check.
    let isMathOnly = !inlines.contains { inline in
      if case .text(let text) = inline.kind { return text.contains { $0.isLetter || $0.isNumber } }
      return false
    }
    let composer = InlineComposer(size: size, weight: weight, displayMath: isMathOnly)
    let text = NSMutableAttributedString()
    let paragraph = NSMutableParagraphStyle()
    paragraph.minimumLineHeight = (size * 1.4).rounded()
    if let marker {
      let indent = size * 1.1
      paragraph.headIndent = indent
      paragraph.tabStops = [NSTextTab(textAlignment: .left, location: indent)]
      text.append(NSAttributedString(string: marker + "\t", attributes: composer.attributes([])))
    }
    composer.append(inlines, to: text)
    text.addAttribute(.paragraphStyle, value: paragraph, range: text.wholeRange)
    return text
  }

  /// The parts of a page that belong together: usually one line each, but a `$$` or
  /// `\begin` block that spans lines is one part. `lines` are zero-based.
  static func parts(of page: String) -> [(lines: Range<Int>, source: String)] {
    let lines = page.components(separatedBy: "\n")
    var parts: [(Range<Int>, String)] = []
    var index = 0
    while index < lines.count {
      var end = index + 1
      if let close = closing(for: lines[index]) {
        let rest = lines[(index + 1)...].firstIndex { $0.contains(close) || $0.allSatisfy(\.isWhitespace) }
        if let rest, lines[rest].contains(close) { end = rest + 1 }
      }
      parts.append((index..<end, lines[index..<end].joined(separator: "\n")))
      index = end
    }
    return parts
  }

  /// The page IDs an article cites, in the order they are numbered.
  static func citations(in markdown: String) -> [String] { MarkdownDocument(markdown).citations }

  /// Styled text as plain text, with formulas as their source. This is what copying gives.
  static func plainText(_ text: NSAttributedString) -> String {
    var output = ""
    text.enumerateAttributes(in: text.wholeRange) { attributes, range, _ in
      if let math = attributes[.attachment] as? MathAttachment {
        // The pieces of one formula are one formula again.
        if math.piece == 0 || output.isEmpty { output += math.source }
      } else if let number = attributes[.citationNumber] as? String {
        output += " [\(number)]"
      } else {
        output += (text.string as NSString).substring(with: range)
      }
    }
    return output.filter { $0 != "\u{2060}" && $0 != "\u{202F}" }
      .replacingOccurrences(of: "\t", with: " ").replacingOccurrences(of: "\u{2028}", with: "\n")
  }

  /// What VoiceOver reads: the same text, with less punctuation inside formulas.
  static func spokenText(_ text: NSAttributedString) -> String {
    plainText(text).filter { !"$\\{}".contains($0) }
  }

  /// The delimiter a line leaves open, if any.
  private static func closing(for line: String) -> String? {
    if line.components(separatedBy: "$$").count % 2 == 0 { return "$$" }
    if line.contains("\\["), !line.contains("\\]") { return "\\]" }
    return nil
  }

  /// A heading's or list item's marker as it should look, the text's weight, and the rest.
  private static func shape(of line: String) -> (marker: String?, weight: CGFloat, words: String) {
    if let match = line.prefixMatch(of: #/\s*#{1,6}\s+/#) { return (nil, 700, String(line[match.range.upperBound...])) }
    guard let match = line.prefixMatch(of: #/\s*([-*•])\s+(?=\S)/#) else { return (nil, 400, line) }
    // A dash stays a dash, because on a page of math it can be a minus sign.
    return (match.1 == "-" ? "–" : "•", 400, String(line[match.range.upperBound...]))
  }
}

extension NSAttributedString {
  var wholeRange: NSRange { NSRange(location: 0, length: length) }
}

extension NSAttributedString.Key {
  /// The page ID behind a citation's number.
  static let citation = NSAttributedString.Key("kc.citation")
  /// The number itself, so copied text can bracket it. Footnotes have one too.
  static let citationNumber = NSAttributedString.Key("kc.citationNumber")
  /// A `Decoration` that the article's layout manager draws behind the text.
  static let decoration = NSAttributedString.Key("kc.decoration")
  /// The title a `[[link]]` points to, whether or not that article exists.
  static let articleTitle = NSAttributedString.Key("kc.articleTitle")
}

/// Finding a font takes longer than anything else in a line of text, so each is found once.
enum Fonts {
  private struct Key: Hashable { let size: CGFloat, weight: CGFloat, italic: Bool }
  private static let lock = NSLock()
  private static var known: [Key: NSFont] = [:]

  static func figtree(_ size: CGFloat, weight: CGFloat, italic: Bool = false) -> NSFont {
    let key = Key(size: size, weight: weight, italic: italic)
    return lock.withLock {
      if let font = known[key] { return font }
      let font = Theme.figtree(size, weight: weight, italic: italic)
      known[key] = font
      return font
    }
  }
}

/// Styles runs of text at one size.
struct InlineComposer {
  let size: CGFloat
  var weight: CGFloat = 400
  var displayMath = false
  /// The number of each citation by page ID, and the letter of each footnote by "note " and its name.
  var numbers: [String: String] = [:]
  var sourceNames: [String: String] = [:]
  var color = Theme.text
  var isRemoved = false

  func attributes(_ style: Inline.Style) -> [NSAttributedString.Key: Any] {
    let weight = style.contains(.strong) ? max(weight, 700) : weight
    var attributes: [NSAttributedString.Key: Any] = [
      .font: Fonts.figtree(size, weight: weight, italic: style.contains(.emphasis)),
      .foregroundColor: isRemoved ? Theme.muted : color,
    ]
    if style.contains(.struck) || isRemoved { attributes[.strikethroughStyle] = NSUnderlineStyle.single.rawValue }
    if style.contains(.highlighted) { attributes[.decoration] = Decoration.highlight }
    return attributes
  }

  func append(_ inlines: [Inline], to text: NSMutableAttributedString) {
    let start = text.length
    for (index, inline) in inlines.enumerated() {
      let before = text.length
      switch inline.kind {
      case .text(let words): text.append(NSAttributedString(string: words, attributes: attributes(inline.style)))
      case .lineBreak: text.append(NSAttributedString(string: "\u{2028}", attributes: attributes([])))
      case .code(let code):
        var style = attributes(inline.style)
        style[.font] = NSFont.monospacedSystemFont(ofSize: size * 0.87, weight: .regular)
        style[.decoration] = Decoration.code
        text.append(NSAttributedString(string: code, attributes: style))
      case .source(let source): append(source: source, to: text)
      case .math(let latex, let display, let source):
        append(math: latex, display: display || displayMath, source: source, to: text)
        // A formula can end a line, but not right before the rest of its word.
        if let next = inlines[safe: index + 1], case .text(let words) = next.kind, let first = words.first, !first.isWhitespace {
          text.append(NSAttributedString(string: "\u{2060}", attributes: attributes([])))
        }
      case .citation(let id), .note(let id):
        // The writer puts a space before each citation. A small gap reads better and doesn't break.
        if text.length > start, text.string.last == " " { text.deleteCharacters(in: NSRange(location: text.length - 1, length: 1)) }
        appendReference(inline.kind, id: id, to: text)
      }
      guard let link = inline.link, text.length > before else { continue }
      let range = NSRange(location: before, length: text.length - before)
      text.addAttribute(.link, value: link, range: range)
      if !isRemoved { text.addAttribute(.foregroundColor, value: Theme.primary, range: range) }
      if case .article(let title) = link, !isRemoved { text.addAttribute(.articleTitle, value: title, range: range) }
      if case .web(let url) = link { text.addAttribute(.toolTip, value: url.absoluteString, range: range) }
    }
  }

  /// Something that can't be drawn, as it was written.
  private func append(source: String, to text: NSMutableAttributedString) {
    var style = attributes([])
    style[.font] = NSFont.monospacedSystemFont(ofSize: size * 0.87, weight: .regular)
    style[.foregroundColor] = Theme.muted
    text.append(NSAttributedString(string: source, attributes: style))
  }

  func append(math latex: String, display: Bool, source: String, to text: NSMutableAttributedString) {
    guard let drawing = MathRenderer.drawing(latex, size: size, display: display) else {
      return append(source: source, to: text)
    }
    let color: MathDrawing.Color = isRemoved ? .removed : color == Theme.muted ? .muted : .text
    for index in drawing.pieces.indices {
      let piece = NSMutableAttributedString(attachment: MathAttachment(drawing, piece: index, source: source, color: color))
      var style = attributes([])
      // The image has its own line through it.
      style[.strikethroughStyle] = nil
      piece.addAttributes(style, range: piece.wholeRange)
      text.append(piece)
    }
  }

  private func appendReference(_ kind: Inline.Kind, id: String, to text: NSMutableAttributedString) {
    var style: [NSAttributedString.Key: Any] = [
      .font: Fonts.figtree(size * 0.69, weight: 600), .baselineOffset: size * 0.34,
      .foregroundColor: isRemoved ? Theme.muted : Theme.primary,
    ]
    if isRemoved { style[.strikethroughStyle] = NSUnderlineStyle.single.rawValue }
    let gap = NSMutableAttributedString(string: "\u{2060}\u{202F}", attributes: style)
    // Two numbers in a row need more room, or 1 and 2 read as 12.
    if text.length > 0, text.attribute(.citationNumber, at: text.length - 1, effectiveRange: nil) != nil {
      gap.addAttribute(.kern, value: size * 0.1, range: gap.wholeRange)
    }
    // Page IDs and the user's own footnote names never mix.
    let isPage = kind == .citation(id)
    let number = numbers[isPage ? id : "note " + id] ?? "?"
    style[.citationNumber] = number
    if isPage {
      style[.citation] = id
      style[.link] = Reference.citation(id)
      style[.toolTip] = sourceNames[id] ?? "Source page"
    } else {
      style[.link] = Reference.note(id)
    }
    gap.append(NSAttributedString(string: number, attributes: style))
    text.append(gap)
  }
}

/// What a small raised number stands for.
enum Reference: Hashable {
  case citation(String)
  case note(String)
}

extension Array {
  subscript(safe index: Int) -> Element? { indices.contains(index) ? self[index] : nil }
}

/// One line of a page, for use in SwiftUI, whose `Text` can't show drawn math.
struct RichLine: NSViewRepresentable {
  let source: String
  var size: CGFloat = 15

  func makeNSView(context: Context) -> Label {
    let label = Label(labelWithAttributedString: NSAttributedString())
    label.isSelectable = false
    label.maximumNumberOfLines = 0
    label.cell?.wraps = true
    label.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
    return label
  }
  func updateNSView(_ label: Label, context: Context) {
    guard label.shown?.source != source || label.shown?.size != size else { return }
    label.shown = (source, size)
    label.attributedStringValue = RichText.line(source, size: size)
  }
  func sizeThatFits(_ proposal: ProposedViewSize, nsView label: Label, context: Context) -> CGSize? {
    let width = proposal.width ?? .greatestFiniteMagnitude
    let fitted = label.sizeThatFits(NSSize(width: width, height: .greatestFiniteMagnitude))
    return CGSize(width: min(ceil(fitted.width), width), height: ceil(fitted.height))
  }

  final class Label: NSTextField {
    var shown: (source: String, size: CGFloat)?
    override func accessibilityValue() -> String? { RichText.spokenText(attributedStringValue) }
  }
}
