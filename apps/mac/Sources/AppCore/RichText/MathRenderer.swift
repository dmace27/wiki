import AppKit
import SwiftMath

/// A formula ready to draw at one size. Colors are chosen when it is drawn, so one
/// layout serves light mode, dark mode, and removed text.
final class MathDrawing {
  /// The parts that can go on different lines. Most formulas have one.
  let pieces: [MathPiece]
  private var images: [Color: [NSImage]] = [:]
  private let lock = NSLock()

  enum Color: Hashable {
    case text, muted
    /// Muted and crossed out, for text a change removes.
    case removed
    var value: NSColor { self == .text ? Theme.text : Theme.muted }
  }

  /// Clear space above math, so a fraction never touches the line before it. The
  /// line after it already starts with some.
  static let margin: CGFloat = 3

  init(pieces: [MathPiece]) { self.pieces = pieces }

  /// One image per piece. It is drawn as vectors each time, never kept as pixels,
  /// so it stays sharp on any screen and follows a change to dark mode.
  func images(_ color: Color) -> [NSImage] {
    lock.withLock {
      if let made = images[color] { return made }
      let made = pieces.map { piece in
        let image = NSImage(size: Self.size(of: piece), flipped: false) { bounds in
          guard let context = NSGraphicsContext.current?.cgContext else { return false }
          color.value.setFill()
          color.value.setStroke()
          context.translateBy(x: 0, y: piece.descent)
          piece.draw(in: context)
          if color == .removed { context.fill(CGRect(x: 0, y: piece.ascent * 0.3, width: bounds.width, height: 1)) }
          return true
        }
        image.cacheMode = .never
        return image
      }
      images[color] = made
      return made
    }
  }

  static func size(of piece: MathPiece) -> CGSize {
    // Slanted letters lean a little past their width.
    CGSize(width: ceil(piece.width * 2) / 2 + 0.5, height: piece.ascent + piece.descent + margin)
  }
}

/// Lays out formulas and keeps them, because the same ones are drawn again on
/// every scroll, selection change, and visit to a page.
enum MathRenderer {
  static var font = MathFont.firaFont

  private final class Key: NSObject {
    let source: String, size: CGFloat, display: Bool
    init(_ source: String, _ size: CGFloat, _ display: Bool) { self.source = source; self.size = size; self.display = display }
    override var hash: Int { var h = Hasher(); h.combine(source); h.combine(size); h.combine(display); return h.finalize() }
    override func isEqual(_ other: Any?) -> Bool {
      guard let other = other as? Key else { return false }
      return source == other.source && size == other.size && display == other.display
    }
  }
  /// The outcome for one source. A failure is kept too, so it is checked only once.
  private final class Entry { let drawing: MathDrawing?; init(_ drawing: MathDrawing?) { self.drawing = drawing } }

  private static let cache: NSCache<Key, Entry> = {
    let cache = NSCache<Key, Entry>()
    cache.totalCostLimit = 16 << 20
    return cache
  }()
  /// SwiftMath's font tables aren't all safe to fill from two threads.
  private static let layoutLock = NSLock()

  /// The formula, or nil if it can't be drawn exactly as written.
  /// - Parameters:
  ///   - size: the size of the text around it. The math font is scaled to match.
  ///   - display: full-size fractions and limits above and below, for a formula on its own line.
  static func drawing(_ latex: String, size: CGFloat, display: Bool) -> MathDrawing? {
    let key = Key(latex, size, display)
    if let entry = cache.object(forKey: key) { return entry.drawing }
    let drawing = layoutLock.withLock { layOut(latex, size: size, display: display) }
    // A laid-out symbol takes roughly 2 KB of Core Text lines and attributes.
    cache.setObject(Entry(drawing), forKey: key, cost: 2048 * (latex.utf8.count + 1))
    return drawing
  }

  static func emptyCache() { cache.removeAllObjects() }

  /// The math size whose lowercase letters are as tall as Figtree's.
  static func mathSize(for size: CGFloat) -> CGFloat {
    size * (Fonts.figtree(100, weight: 400).xHeight / 100) / MathEmbedding.xHeight(of: font)
  }

  private static func layOut(_ latex: String, size: CGFloat, display: Bool) -> MathDrawing? {
    guard let source = MathSource(latex),
      let (pieces, inventory) = MathEmbedding.layout(
        source.latex, font: font, size: mathSize(for: size), display: display, characters: source.characters,
        // Short formulas stay whole; breaking them would only look odd.
        alignments: source.alignments, breakWidth: size * 8),
      isComplete(inventory, for: source),
      pieces.allSatisfy({ ($0.width + $0.ascent + $0.descent).isFinite })
    else { return nil }
    return MathDrawing(pieces: pieces)
  }

  /// Whether everything in the source will be on the page, and nothing else.
  static func isComplete(_ inventory: MathInventory, for source: MathSource) -> Bool {
    guard !inventory.isIncomplete, inventory.fractionRules == source.fractionRules else { return false }
    var expected: [Character: Int] = [:]
    for symbol in source.symbols where symbol != " " { expected[plain(symbol), default: 0] += 1 }
    var decorations = inventory.decorations

    func find(_ character: Character) -> Bool {
      guard let count = expected[character], count > 0 else { return false }
      expected[character] = count - 1
      return true
    }
    for drawn in inventory.characters where !drawn.isWhitespace {
      if find(plain(drawn)) { continue }
      // A letter and its accent can be set as one character.
      var parts = String(drawn).decomposedStringWithCanonicalMapping.unicodeScalars
      while parts.count > 1, let mark = parts.last, mark.properties.canonicalCombiningClass != .notReordered {
        parts.removeLast()
        decorations += 1
      }
      guard find(plain(Character(String(parts)))) else { return false }
    }
    // What isn't text must be a delimiter or a large operator, placed by glyph.
    return expected.values.reduce(0, +) == inventory.glyphs && decorations == source.decorations
  }

  /// A styled letter such as 𝑥 or ℝ as the letter it styles.
  private static func plain(_ character: Character) -> Character {
    guard let scalar = character.unicodeScalars.first,
      (0x1D400...0x1D7FF).contains(scalar.value) || (0x2100...0x214F).contains(scalar.value)
    else { return character }
    return String(character).precomposedStringWithCompatibilityMapping.first ?? character
  }
}

/// Math inside text. It remembers its source, for copying and for VoiceOver.
final class MathAttachment: NSTextAttachment {
  /// The whole formula as written, with its dollar signs.
  let source: String
  /// Which piece of the formula this is.
  let piece: Int
  private let natural: CGRect

  init(_ drawing: MathDrawing, piece index: Int, source: String, color: MathDrawing.Color) {
    self.source = source
    piece = index
    let piece = drawing.pieces[index]
    natural = CGRect(origin: CGPoint(x: 0, y: -piece.descent), size: MathDrawing.size(of: piece))
    super.init(data: nil, ofType: nil)
    image = drawing.images(color)[index]
    bounds = natural
  }
  required init?(coder: NSCoder) { fatalError("Not archived") }

  /// A formula wider than the column shrinks to fit instead of being cut off.
  private func fitted(to width: CGFloat) -> CGRect {
    guard width > 40, natural.width > width else { return natural }
    let scale = width / natural.width
    return CGRect(x: 0, y: natural.minY * scale, width: width, height: natural.height * scale)
  }
  override func attachmentBounds(
    for textContainer: NSTextContainer?, proposedLineFragment line: CGRect, glyphPosition: CGPoint, characterIndex: Int
  ) -> CGRect { fitted(to: line.width - 2 * (textContainer?.lineFragmentPadding ?? 0)) }
  override func attachmentBounds(
    for attributes: [NSAttributedString.Key: Any], location: any NSTextLocation, textContainer: NSTextContainer?,
    proposedLineFragment line: CGRect, position: CGPoint
  ) -> CGRect { fitted(to: line.width - 2 * (textContainer?.lineFragmentPadding ?? 0)) }
}
