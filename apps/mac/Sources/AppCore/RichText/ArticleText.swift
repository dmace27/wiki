import AppKit
import SwiftUI

/// A whole article: selectable, scrollable, with clickable links and citations.
///
/// Each source page it cites becomes a small number. `RichText.citations(in:)` gives
/// the pages in that order, for a list beside the article.
struct ArticleText: NSViewRepresentable {
  let markdown: String
  /// An earlier version. Its removed words are struck through and new ones are tinted.
  var comparedTo: String?
  /// The page ID whose citations are highlighted, and scrolled to if none is in view.
  var selectedCitation: String?
  /// False leaves out the title, for a screen that already shows it.
  var showsTitle = true
  /// Puts the text this far from the left edge. Without it the column is centered.
  var leading: CGFloat?
  /// Whether an article with this title exists. Links to others look and act like plain text.
  var linkExists: (String) -> Bool = { _ in true }
  /// A citation was clicked. The value is the page ID in `[^PAGE_ID]`.
  var onCitation: (String) -> Void = { _ in }
  /// A `[[Title]]` link was clicked. The value is the title, not the words shown for it.
  var onLink: (String) -> Void = { _ in }

  /// Above this size the text is prepared away from the main thread.
  private static let longArticle = 24_000

  func makeCoordinator() -> Coordinator { Coordinator() }

  func makeNSView(context: Context) -> NSScrollView {
    let scroll = NSScrollView()
    scroll.hasVerticalScroller = true
    scroll.autohidesScrollers = true
    scroll.drawsBackground = false
    scroll.documentView = context.coordinator.view
    return scroll
  }

  func updateNSView(_ scroll: NSScrollView, context: Context) {
    let coordinator = context.coordinator
    coordinator.onCitation = onCitation
    coordinator.onLink = onLink
    coordinator.selected = selectedCitation
    coordinator.linkExists = linkExists
    coordinator.view.leading = leading
    let version = [markdown, comparedTo, showsTitle ? "title" : nil]
    if coordinator.version != version {
      coordinator.version = version
      coordinator.loading?.cancel()
      if markdown.utf8.count + (comparedTo?.utf8.count ?? 0) <= Self.longArticle {
        coordinator.show(ArticleComposer.compose(markdown, comparedTo: comparedTo, showsTitle: showsTitle))
      } else {
        let (markdown, before, showsTitle) = (markdown, comparedTo, showsTitle)
        coordinator.loading = Task { @MainActor in
          let article = await Task.detached(priority: .userInitiated) {
            ArticleComposer.compose(markdown, comparedTo: before, showsTitle: showsTitle)
          }.value
          if !Task.isCancelled { coordinator.show(article) }
        }
      }
    } else {
      coordinator.view.updateLinks(linkExists)
      coordinator.view.select(citation: selectedCitation)
    }
  }

  static func dismantleNSView(_ scroll: NSScrollView, coordinator: Coordinator) { coordinator.loading?.cancel() }

  @MainActor final class Coordinator: NSObject, NSTextViewDelegate {
    let view = ArticleTextView.make()
    var version: [String?]?
    var loading: Task<Void, Never>?
    var selected: String?
    var linkExists: (String) -> Bool = { _ in true }
    var onCitation: (String) -> Void = { _ in }
    var onLink: (String) -> Void = { _ in }

    override init() {
      super.init()
      view.delegate = self
    }

    func show(_ article: ComposedArticle) {
      view.textStorage?.setAttributedString(article.text)
      view.updateLinks(linkExists)
      view.setSelectedRange(NSRange(location: 0, length: 0))
      view.scroll(.zero)
      view.select(citation: selected)
    }

    func textView(_ textView: NSTextView, clickedOnLink link: Any, at index: Int) -> Bool {
      switch link {
      case Reference.citation(let id): onCitation(id)
      case Reference.note(let id): view.reveal(footnote: id)
      case Inline.Link.article(let title): onLink(title)
      case Inline.Link.web(let url): NSWorkspace.shared.open(url)
      default: return false
      }
      return true
    }
  }
}

/// The text view behind `ArticleText`.
///
/// It uses TextKit 1. The boxes, bars, and tints behind the text need the exact
/// position of every line, which a layout manager gives directly. Laying out the
/// whole article up front also keeps the scroll bar honest.
final class ArticleTextView: NSTextView {
  private var articleLayout: ArticleLayoutManager { layoutManager as! ArticleLayoutManager }

  static func make() -> ArticleTextView {
    let storage = NSTextStorage()
    let layout = ArticleLayoutManager()
    let container = NSTextContainer(size: NSSize(width: ArticleComposer.measure, height: .greatestFiniteMagnitude))
    container.lineFragmentPadding = 0
    // The view sets the width, because the column can be narrower than the window.
    container.widthTracksTextView = false
    layout.addTextContainer(container)
    storage.addLayoutManager(layout)

    let view = ArticleTextView(frame: .zero, textContainer: container)
    view.isEditable = false
    view.isSelectable = true
    view.drawsBackground = false
    view.isVerticallyResizable = true
    view.autoresizingMask = [.width]
    view.maxSize = NSSize(width: CGFloat.greatestFiniteMagnitude, height: .greatestFiniteMagnitude)
    view.usesFindBar = true
    view.isIncrementalSearchingEnabled = true
    // Links keep the colors the composer gave them.
    view.linkTextAttributes = [.cursor: NSCursor.pointingHand]
    view.setAccessibilityLabel("Article")
    view.fitColumn()
    return view
  }

  // MARK: Column

  /// The text's distance from the left edge, or nil to center it.
  var leading: CGFloat? { didSet { if leading != oldValue { fitColumn() } } }

  /// Keeps lines at most 68 characters wide, in the middle of a wide window.
  private func fitColumn() {
    let margin = leading ?? Theme.xl
    let width = max(100, min(ArticleComposer.measure, frame.width - 2 * margin))
    left = leading ?? ((frame.width - width) / 2).rounded(.down)
    if textContainer?.size.width != width { textContainer?.size.width = width }
    if textContainerInset.height != Theme.xxl { textContainerInset = NSSize(width: 0, height: Theme.xxl) }
    invalidateTextContainerOrigin()
    needsDisplay = true
  }
  private var left: CGFloat = 0
  /// With a `leading` edge the text sits under a screen's own header, which has
  /// its own space. The room saved above goes below the text.
  override var textContainerOrigin: NSPoint { NSPoint(x: left, y: leading == nil ? Theme.xxl : Theme.md) }
  override func setFrameSize(_ size: NSSize) {
    super.setFrameSize(size)
    fitColumn()
  }

  override func draw(_ dirty: NSRect) {
    articleLayout.drawBlocks(in: dirty, at: textContainerOrigin)
    super.draw(dirty)
  }

  // MARK: Links and citations

  /// Shows links to articles that exist as links, and the others as plain words.
  func updateLinks(_ exists: (String) -> Bool) {
    guard let storage = textStorage else { return }
    var changes: [(NSRange, String, Bool)] = []
    storage.enumerateAttributes(in: storage.wholeRange) { attributes, range, _ in
      guard let title = attributes[.articleTitle] as? String else { return }
      let isLink = exists(title)
      if isLink != (attributes[.link] != nil) { changes.append((range, title, isLink)) }
    }
    guard !changes.isEmpty else { return }
    storage.beginEditing()
    for (range, title, isLink) in changes {
      if isLink { storage.addAttribute(.link, value: Inline.Link.article(title), range: range) } else { storage.removeAttribute(.link, range: range) }
      storage.addAttribute(.foregroundColor, value: isLink ? Theme.primary : Theme.text, range: range)
    }
    storage.endEditing()
  }

  func select(citation id: String?) {
    guard articleLayout.selectedCitation != id || awaitsReveal else { return }
    articleLayout.selectedCitation = id
    awaitsReveal = false
    needsDisplay = true
    guard let id, let storage = textStorage else { return }
    var places: [NSRange] = []
    storage.enumerateAttribute(.citation, in: storage.wholeRange) { value, range, _ in
      if value as? String == id { places.append(range) }
    }
    // Before the view is on screen there is no "in view" yet; `layout` comes back to it.
    guard window != nil, visibleRect.height > 0 else { awaitsReveal = true; return }
    // Don't move the text under someone who just clicked a number in it.
    let isInView = places.contains { visibleRect.intersects(frame(of: $0)) }
    if !isInView, let first = places.first { reveal(first) }
  }

  private var awaitsReveal = false
  override func layout() {
    super.layout()
    if awaitsReveal { select(citation: articleLayout.selectedCitation) }
  }

  func reveal(footnote id: String) {
    guard let storage = textStorage else { return }
    storage.enumerateAttribute(.footnote, in: storage.wholeRange) { value, range, stop in
      if value as? String == id { reveal(range); stop.pointee = true }
    }
  }

  private func reveal(_ range: NSRange) { scrollToVisible(frame(of: range).insetBy(dx: 0, dy: -80)) }

  private func frame(of range: NSRange) -> NSRect {
    guard let layoutManager, let textContainer else { return .zero }
    let glyphs = layoutManager.glyphRange(forCharacterRange: range, actualCharacterRange: nil)
    return layoutManager.boundingRect(forGlyphRange: glyphs, in: textContainer)
      .offsetBy(dx: textContainerOrigin.x, dy: textContainerOrigin.y)
  }

  // MARK: Copying

  override var writablePasteboardTypes: [NSPasteboard.PasteboardType] { [.string] }
  override func writeSelection(to pasteboard: NSPasteboard, type: NSPasteboard.PasteboardType) -> Bool {
    guard type == .string, let storage = textStorage else { return super.writeSelection(to: pasteboard, type: type) }
    let parts = selectedRanges.map { RichText.plainText(storage.attributedSubstring(from: $0.rangeValue)) }
    return pasteboard.setString(parts.joined(separator: "\n"), forType: .string)
  }

  // MARK: Keyboard

  /// The app has no Find menu, so the usual shortcuts are handled here.
  override func performKeyEquivalent(with event: NSEvent) -> Bool {
    let keys = event.modifierFlags.intersection([.command, .shift, .option, .control])
    let action: NSTextFinder.Action
    switch (keys, event.charactersIgnoringModifiers?.lowercased()) {
    case (.command, "f"): action = .showFindInterface
    case (.command, "g"): action = .nextMatch
    case ([.command, .shift], "g"): action = .previousMatch
    default: return super.performKeyEquivalent(with: event)
    }
    let sender = NSMenuItem()
    sender.tag = action.rawValue
    performTextFinderAction(sender)
    return true
  }

  /// Tab walks through links and citations and Return opens one. After the last, Tab leaves the article.
  override func keyDown(with event: NSEvent) {
    switch event.keyCode {
    case 48:
      if !selectLink(forward: !event.modifierFlags.contains(.shift)) { super.keyDown(with: event) }
    case 36, 76:
      let index = selectedRange().location
      guard selectedRange().length > 0, let link = textStorage?.attribute(.link, at: index, effectiveRange: nil) else {
        return super.keyDown(with: event)
      }
      clicked(onLink: link, at: index)
    default: super.keyDown(with: event)
    }
  }
  override func insertTab(_ sender: Any?) { window?.selectNextKeyView(sender) }
  override func insertBacktab(_ sender: Any?) { window?.selectPreviousKeyView(sender) }

  private func selectLink(forward: Bool) -> Bool {
    guard let storage = textStorage else { return false }
    var links: [NSRange] = []
    storage.enumerateAttribute(.link, in: storage.wholeRange) { value, range, _ in if value != nil { links.append(range) } }
    let current = selectedRange()
    let next = forward ? links.first { $0.location >= current.upperBound } : links.last { $0.upperBound <= current.location }
    guard let next else { return false }
    setSelectedRange(next)
    scrollRangeToVisible(next)
    return true
  }

  // MARK: VoiceOver

  override func accessibilityValue() -> String? { textStorage.map(RichText.spokenText) }
  override func accessibilityString(for range: NSRange) -> String? {
    accessibilityAttributedString(for: range)?.string
  }
  override func accessibilityAttributedString(for range: NSRange) -> NSAttributedString? {
    guard let storage = textStorage, range.location >= 0, range.upperBound <= storage.length else { return nil }
    return NSAttributedString(string: RichText.spokenText(storage.attributedSubstring(from: range)))
  }
}

/// Draws what isn't text: boxes behind code, bars beside quotes, and tints.
final class ArticleLayoutManager: NSLayoutManager {
  var selectedCitation: String?

  /// Draws what belongs to whole blocks. The text view calls this itself, because the
  /// background below is clipped to the column and these shapes reach outside it.
  func drawBlocks(in dirty: NSRect, at origin: NSPoint) {
    guard let storage = textStorage, let container = textContainers.first else { return }
    let area = dirty.offsetBy(dx: -origin.x, dy: -origin.y).insetBy(dx: 0, dy: -Theme.lg)
    let characters = characterRange(forGlyphRange: glyphRange(forBoundingRect: area, in: container), actualGlyphRange: nil)
    storage.enumerateAttribute(.block, in: characters) { value, range, _ in
      guard let block = value as? BlockDecoration, block.isDrawn else { return }
      // The whole block, even if only part of it is being redrawn.
      var whole = range
      _ = storage.attribute(.block, at: range.location, longestEffectiveRange: &whole, in: storage.wholeRange)
      draw(block, over: whole, in: container, at: origin)
    }
  }

  override func drawBackground(forGlyphRange glyphs: NSRange, at origin: NSPoint) {
    if let storage = textStorage, let container = textContainers.first {
      let characters = characterRange(forGlyphRange: glyphs, actualGlyphRange: nil)
      storage.enumerateAttribute(.decoration, in: characters) { value, range, _ in
        switch value as? Decoration {
        case .added: fill(range, Theme.tint(Theme.ready), container, origin)
        case .highlight: fill(range, Theme.tint(Theme.check), container, origin)
        case .code: fill(range, Theme.hover, container, origin)
        case nil: break
        }
      }
      if let selectedCitation {
        storage.enumerateAttribute(.citation, in: characters) { value, range, _ in
          if value as? String == selectedCitation { drawPill(range, container, origin) }
        }
      }
    }
    super.drawBackground(forGlyphRange: glyphs, at: origin)
  }

  private func draw(_ block: BlockDecoration, over range: NSRange, in container: NSTextContainer, at origin: NSPoint) {
    // Without the line break, whose paragraph spacing isn't part of the block.
    let glyphs = glyphRange(forCharacterRange: range, actualCharacterRange: nil)
    var area = NSRect.null
    enumerateLineFragments(forGlyphRange: glyphs) { _, used, _, _, _ in area = area.union(used) }
    guard !area.isNull else { return }
    // Line spacing is added above the letters, so the shape starts a little lower to look centered.
    let slack: CGFloat = 4
    let full = NSRect(x: origin.x, y: area.minY + slack + origin.y, width: container.size.width, height: area.height - slack)

    if block.isAdded {
      Theme.tint(Theme.ready).setFill()
      NSBezierPath(roundedRect: full.insetBy(dx: -Theme.sm, dy: -2), xRadius: 4, yRadius: 4).fill()
    }
    if block.isChanged {
      Theme.ready.setFill()
      NSRect(x: full.minX - Theme.lg, y: full.minY, width: 2, height: full.height).fill()
    }
    for level in 0..<block.quote {
      Theme.border.setFill()
      let x = full.minX + block.indent - CGFloat(block.quote - level) * 16
      NSRect(x: x, y: full.minY, width: 2, height: full.height).fill()
    }
    switch block.shape {
    case .none: break
    case .code:
      Theme.hover.setFill()
      let box = NSRect(x: full.minX + block.indent, y: full.minY - Theme.sm, width: full.width - block.indent, height: full.height + 2 * Theme.sm)
      NSBezierPath(roundedRect: box, xRadius: Theme.controlRadius, yRadius: Theme.controlRadius).fill()
    case .rule:
      Theme.border.setFill()
      NSRect(x: full.minX + block.indent, y: full.midY.rounded(), width: full.width - block.indent, height: 1).fill()
    case .tableRow:
      Theme.border.setFill()
      NSRect(x: full.minX + block.indent, y: full.maxY + 4, width: block.width, height: 1).fill()
    case .footnotes:
      Theme.border.setFill()
      NSRect(x: full.minX, y: full.minY - Theme.md, width: 80, height: 1).fill()
    }
  }

  /// The baseline of the line a glyph is on, from the top of the text.
  private func baseline(at glyph: Int) -> CGFloat {
    var line = NSRange()
    let fragment = lineFragmentRect(forGlyphAt: glyph, effectiveRange: &line)
    // A citation is raised, so measure a glyph that isn't.
    let index = (line.location..<line.upperBound).first {
      textStorage?.attribute(.baselineOffset, at: characterIndexForGlyph(at: $0), effectiveRange: nil) == nil
    } ?? glyph
    // Math is positioned by its bottom edge.
    let math = textStorage?.attribute(.attachment, at: characterIndexForGlyph(at: index), effectiveRange: nil) as? NSTextAttachment
    return fragment.minY + location(forGlyphAt: index).y + (math?.bounds.minY ?? 0)
  }

  /// A tint behind words, as tall as the letters, or as the math if that is taller.
  private func fill(_ range: NSRange, _ color: NSColor, _ container: NSTextContainer, _ origin: NSPoint) {
    guard let storage = textStorage else { return }
    let glyphs = glyphRange(forCharacterRange: range, actualCharacterRange: nil)
    color.setFill()
    enumerateLineFragments(forGlyphRange: glyphs) { _, _, _, line, _ in
      var part = NSIntersectionRange(line, glyphs)
      let text = storage.string as NSString
      // Not the space where the line breaks.
      while part.length > 0, part.upperBound == line.upperBound,
        [0x20, 0x0A, 0x2028].contains(text.character(at: self.characterIndexForGlyph(at: part.upperBound - 1))) { part.length -= 1 }
      guard part.length > 0 else { return }
      let words = self.boundingRect(forGlyphRange: part, in: container)
      var above: CGFloat = 15, below: CGFloat = 5
      storage.enumerateAttribute(.attachment, in: self.characterRange(forGlyphRange: part, actualGlyphRange: nil)) { value, _, _ in
        guard let math = value as? NSTextAttachment else { return }
        above = max(above, math.bounds.maxY)
        below = max(below, 2 - math.bounds.minY)
      }
      let box = NSRect(x: words.minX - 1, y: self.baseline(at: part.location) - above, width: words.width + 2, height: above + below)
      NSBezierPath(roundedRect: box.offsetBy(dx: origin.x, dy: origin.y), xRadius: 3, yRadius: 3).fill()
    }
  }

  private func drawPill(_ range: NSRange, _ container: NSTextContainer, _ origin: NSPoint) {
    let glyphs = glyphRange(forCharacterRange: range, actualCharacterRange: nil)
    let number = boundingRect(forGlyphRange: glyphs, in: container)
    let middle = baseline(at: glyphs.location) - ArticleComposer.size * 0.34 - 3.8
    let width = max(number.width + 5, 14)
    let pill = NSRect(x: number.midX - width / 2, y: middle - 7.5, width: width, height: 15)
    Theme.tint(Theme.primary).setFill()
    NSBezierPath(roundedRect: pill.offsetBy(dx: origin.x, dy: origin.y), xRadius: 4, yRadius: 4).fill()
  }
}
