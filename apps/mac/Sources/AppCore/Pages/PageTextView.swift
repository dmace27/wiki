import AppKit

/// A page's text, edited like Obsidian's live preview. Every line is drawn as it
/// reads, with real math, except the lines the caret or selection touches, which
/// show their source.
///
/// It is one text view, so typing, selecting, and input methods are the system's
/// own. `PageEdit` holds the real text. The view's storage has one paragraph per
/// line: source for `active` lines, drawn text for the rest. Only active lines
/// can be edited in place; an edit reaching past them goes through the model.
class PageTextView: NSTextView {
  static let size: CGFloat = 15
  private static let lineHeight: CGFloat = 24
  private static let gap: CGFloat = 8
  private static let reasonHeight: CGFloat = 22
  /// 68 characters, the longest comfortable line.
  private static let maxWidth: CGFloat = 560
  private static let margin: CGFloat = 24

  private(set) var edit: PageEdit?
  /// Lines showing their source. Nil while nobody is typing.
  private(set) var active: ClosedRange<Int>?
  /// Left and right turn pages while nobody is typing.
  var onTurnPage: (Int) -> Void = { _ in }

  private let ownStorage: NSTextStorage
  /// Where each line starts in the storage.
  private var starts: [Int] = [0]
  private var drawnRevision = -1
  /// The view is changing itself, so selection and text events aren't the user's.
  private var isUpdating = false
  private var isTracking = false
  private var step = PageEdit.Step.other
  private var settleQueued = false
  /// Which end of the selection moves with Shift. AppKit forgets when the text
  /// around the selection is redrawn.
  private var span: TextSpan?
  /// The column Up and Down keep to. AppKit's own is lost when a line is redrawn.
  private var column: CGFloat?
  private var hovered: Int?
  private var drawnWidth: CGFloat = 0

  init() {
    ownStorage = NSTextStorage()
    let layout = NSLayoutManager()
    let container = NSTextContainer(size: NSSize(width: 400, height: CGFloat.greatestFiniteMagnitude))
    container.widthTracksTextView = false  // setFrameSize decides
    container.lineFragmentPadding = 0
    ownStorage.addLayoutManager(layout)
    layout.addTextContainer(container)
    super.init(frame: NSRect(x: 0, y: 0, width: 400, height: 100), textContainer: container)
    isEditable = false
    allowsUndo = false  // PageEdit undoes across the whole page
    drawsBackground = false
    isVerticallyResizable = true
    maxSize = NSSize(width: CGFloat.greatestFiniteMagnitude, height: CGFloat.greatestFiniteMagnitude)
    insertionPointColor = Theme.primary
    selectedTextAttributes = [.backgroundColor: Theme.tint(Theme.primary)]
    // Nothing may change math behind the user's back.
    isAutomaticQuoteSubstitutionEnabled = false
    isAutomaticDashSubstitutionEnabled = false
    isAutomaticTextReplacementEnabled = false
    isAutomaticSpellingCorrectionEnabled = false
    isAutomaticLinkDetectionEnabled = false
    isAutomaticDataDetectionEnabled = false
    isAutomaticTextCompletionEnabled = false
    isContinuousSpellCheckingEnabled = false
    isGrammarCheckingEnabled = false
    smartInsertDeleteEnabled = false
    inlinePredictionType = .no
    writingToolsBehavior = .none
    mathExpressionCompletionType = .no
    usesFontPanel = false
    usesRuler = false
    setAccessibilityLabel("Page text")
  }
  // Required when adding an initializer; the app only uses the one above.
  override init(frame: NSRect, textContainer: NSTextContainer?) {
    ownStorage = NSTextStorage()
    super.init(frame: frame, textContainer: textContainer)
  }
  required init?(coder: NSCoder) { fatalError("not used") }

  // MARK: Showing a page

  /// Show a page, or catch up with changes made outside this view.
  func show(_ edit: PageEdit) {
    let isNewPage = edit !== self.edit
    guard isNewPage || edit.revision != drawnRevision else { return }
    self.edit = edit
    hovered = nil
    redraw(selecting: edit.selection)
    if isNewPage { enclosingScrollView?.contentView.scroll(to: .zero) }
  }

  /// Build the whole page again, with the lines `span` touches as source.
  private func redraw(selecting span: TextSpan?) {
    guard let edit else { return }
    isUpdating = true
    defer { isUpdating = false }
    drawnRevision = edit.revision
    let limited = span.map { TextSpan(edit.text.clamp($0.anchor), edit.text.clamp($0.head)) }
    active = limited?.lines
    let whole = NSMutableAttributedString()
    for line in edit.text.lines.indices {
      if line > 0 { whole.append(NSAttributedString(string: "\n")) }
      whole.append(drawn(line))
    }
    if hasMarkedText() { unmarkText() }
    ownStorage.setAttributedString(whole)
    findStarts()
    for line in edit.text.lines.indices { layOut(line) }
    finishUpdate(limited)
  }

  /// Change which lines show their source, touching only those lines.
  private func activate(_ lines: ClosedRange<Int>?, selecting span: TextSpan?) {
    guard let edit else { return }
    isUpdating = true
    defer { isUpdating = false }
    let anchorLine = span?.head.line
    let before = anchorLine.map { frame(ofLine: $0).minY }
    let old = active
    let changed = edit.text.lines.indices.filter { (old?.contains($0) ?? false) != (lines?.contains($0) ?? false) }
    active = lines
    ownStorage.beginEditing()
    // Last first, so the earlier starts stay right.
    for line in changed.reversed() { ownStorage.replaceCharacters(in: range(ofLine: line), with: drawn(line)) }
    findStarts()
    for line in changed { layOut(line) }
    ownStorage.endEditing()
    finishUpdate(span)
    // Drawn math is taller than its source. Keep the line the user went to
    // where it was on screen instead of letting it jump.
    if let anchorLine, let before, !changed.isEmpty, let clip = enclosingScrollView?.contentView {
      let moved = frame(ofLine: anchorLine).minY - before
      if abs(moved) > 0.5, clip.bounds.minY > 0 {
        clip.scroll(to: clip.constrainBoundsRect(clip.bounds.offsetBy(dx: 0, dy: moved)).origin)
        enclosingScrollView?.reflectScrolledClipView(clip)
      }
    }
  }

  private func finishUpdate(_ span: TextSpan?) {
    self.span = span
    if edit?.selection != span { edit?.selection = span }
    isEditable = active != nil
    let place = span.map { NSRange(location: location(of: $0.start), length: location(of: $0.end) - location(of: $0.start)) }
    setSelectedRange(place ?? NSRange(location: 0, length: 0))
    typingAttributes = Self.sourceAttributes
    needsDisplay = true
  }

  // MARK: Lines

  private static var sourceAttributes: [NSAttributedString.Key: Any] {
    [.font: Theme.figtree(size, weight: 400), .foregroundColor: Theme.text]
  }
  private static let formula = try! NSRegularExpression(pattern: #"(\$\$?)(?!\s*\$)[^$]+\1"#)

  private func drawn(_ line: Int) -> NSAttributedString {
    let source = edit!.text.lines[line].text
    if active?.contains(line) ?? false { return Self.styledSource(source) }
    let drawn = RichText.line(source, size: Self.size)
    // One line must stay one paragraph, or lines and storage would drift apart.
    return drawn.string.contains("\n") ? Self.styledSource(source) : drawn
  }

  /// Source reads like the drawn line, with only the LaTeX in a code font.
  private static func styledSource(_ source: String) -> NSAttributedString {
    let text = NSMutableAttributedString(string: source, attributes: sourceAttributes)
    let code = NSFont.monospacedSystemFont(ofSize: size - 1.5, weight: .regular)
    for match in formula.matches(in: source, range: NSRange(location: 0, length: text.length)) {
      text.addAttribute(.font, value: code, range: match.range)
    }
    return text
  }

  /// Paragraph spacing. Doubtful lines keep room for their reason, so pointing
  /// at one never moves the text.
  private func layOut(_ line: Int) {
    let style = NSMutableParagraphStyle()
    style.minimumLineHeight = Self.lineHeight
    style.paragraphSpacing = spacing(after: line)
    var place = range(ofLine: line)
    if place.upperBound < ownStorage.length { place.length += 1 }  // its line break
    guard place.length > 0 else { return }
    ownStorage.addAttribute(.paragraphStyle, value: style, range: place)
    let end = NSRange(location: place.upperBound - 1, length: 1)
    if ownStorage.mutableString.character(at: end.location) == 0x0A {
      ownStorage.addAttributes(Self.sourceAttributes, range: end)
    }
  }

  private func spacing(after line: Int) -> CGFloat {
    guard let doubt = edit?.text.lines[line].doubt else { return Self.gap }
    guard active?.contains(line) ?? false else { return Self.gap + Self.reasonHeight }
    // The current line has room for the whole reason.
    let text = Self.reason(doubt)
    let height = text.boundingRect(with: NSSize(width: textWidth, height: 200), options: .usesLineFragmentOrigin).height
    return Self.gap + max(Self.reasonHeight, height.rounded(.up) + 7)
  }

  private var textWidth: CGFloat { max(textContainer?.size.width ?? 0, 40) }

  private func findStarts() {
    starts = [0]
    let text = ownStorage.mutableString
    var from = 0
    while from < text.length {
      let found = text.range(of: "\n", range: NSRange(location: from, length: text.length - from))
      guard found.location != NSNotFound else { break }
      starts.append(found.upperBound)
      from = found.upperBound
    }
  }

  /// A line's characters in the storage, without its line break.
  private func range(ofLine line: Int) -> NSRange {
    let end = line + 1 < starts.count ? starts[line + 1] - 1 : ownStorage.length
    return NSRange(location: starts[line], length: end - starts[line])
  }

  // MARK: Places

  private func location(of point: TextPoint) -> Int {
    let range = range(ofLine: min(point.line, starts.count - 1))
    return range.location + min(point.offset, range.length)
  }

  /// The place in the real text for a place in the storage.
  func point(at location: Int) -> TextPoint {
    let line = max((starts.firstIndex { $0 > location } ?? starts.count) - 1, 0)
    let range = range(ofLine: line)
    let offset = min(max(location - range.location, 0), range.length)
    guard let edit, !(active?.contains(line) ?? false) else { return TextPoint(line: line, offset: offset) }
    let text = ownStorage.mutableString.substring(with: range)
    return TextPoint(line: line, offset: sourceOffset(ofDrawn: offset, in: text, source: edit.text.lines[line].text))
  }

  /// The whole width of a line on screen, without the space after it.
  private func frame(ofLine line: Int) -> NSRect {
    guard let layoutManager, let textContainer, line < starts.count else { return .zero }
    layoutManager.ensureLayout(for: textContainer)
    let characters = range(ofLine: line)
    var rect = NSRect.null
    if characters.location >= ownStorage.length {
      rect = layoutManager.extraLineFragmentRect  // an empty last line
      if rect.isEmpty { rect = NSRect(x: 0, y: 0, width: 1, height: Self.lineHeight) }
    } else {
      // An empty line still has its line break to measure.
      let measured = NSRange(location: characters.location, length: max(characters.length, 1))
      let glyphs = layoutManager.glyphRange(forCharacterRange: measured, actualCharacterRange: nil)
      layoutManager.enumerateLineFragments(forGlyphRange: glyphs) { fragment, _, _, _, _ in rect = rect.union(fragment) }
      // The last paragraph of the text gets no spacing after it.
      if characters.upperBound < ownStorage.length { rect.size.height -= spacing(after: line) }
    }
    rect.origin.y += textContainerOrigin.y
    rect.origin.x = textContainerOrigin.x
    rect.size.width = textWidth
    return rect
  }

  // MARK: Following the caret

  /// Make the lines the selection touches show their source, and the others not.
  private func settle() {
    guard active != nil, !isUpdating, !isTracking, !hasMarkedText(), let edit else { return }
    let selected = selectedRange()
    var now = TextSpan(point(at: selected.location), point(at: selected.upperBound))
    if let span, span.start == now.start, span.end == now.end { now = span }
    if now.lines != active { edit.endUndoGroup(); activate(now.lines, selecting: now) }
    else { span = now; edit.selection = now }
  }

  override func setSelectedRanges(_ ranges: [NSValue], affinity: NSSelectionAffinity, stillSelecting: Bool) {
    super.setSelectedRanges(ranges, affinity: affinity, stillSelecting: stillSelecting)
    // Accessibility and services also move the caret. Catch up once they're done.
    guard !isUpdating, !isTracking, active != nil, !settleQueued else { return }
    settleQueued = true
    DispatchQueue.main.async { [weak self] in
      self?.settleQueued = false
      self?.settle()
    }
  }

  func beginEditing(at point: TextPoint) {
    guard let edit else { return }
    window?.makeFirstResponder(self)
    let place = edit.text.clamp(point)
    edit.endUndoGroup()
    activate(place.line...place.line, selecting: TextSpan(caret: place))
    scrollRangeToVisible(selectedRange())
  }

  func endEditing() {
    guard active != nil else { return }
    if hasMarkedText() { unmarkText() }
    activate(nil, selecting: nil)
    // Text that waited for the caret may have come in.
    if let edit, edit.revision != drawnRevision { redraw(selecting: nil) }
  }

  func goToNextDoubt() {
    guard let edit, let line = edit.text.nextDoubt(after: active?.upperBound) else { return }
    beginEditing(at: TextPoint(line: line, offset: edit.text.lines[line].text.utf16.count))
    var target = frame(ofLine: line)
    target.size.height += spacing(after: line)
    scrollToVisible(target)
    if let doubt = edit.text.lines[line].doubt {
      NSAccessibility.post(element: self, notification: .announcementRequested, userInfo: [
        .announcement: Self.reason(doubt).string, .priority: NSAccessibilityPriorityLevel.medium.rawValue,
      ])
    }
  }

  override func resignFirstResponder() -> Bool {
    let resigns = super.resignFirstResponder()
    if resigns { endEditing() }
    return resigns
  }

  // MARK: Editing

  override func shouldChangeText(in place: NSRange, replacementString: String?) -> Bool {
    guard !isUpdating else { return true }
    guard let edit, let active, let replacementString else { return false }
    let allowed = NSRange(location: starts[active.lowerBound], length: range(ofLine: active.upperBound).upperBound - starts[active.lowerBound])
    if place.location >= allowed.location, place.upperBound <= allowed.upperBound {
      let line = point(at: place.location).line
      if replacementString.isEmpty { step = .deleting(line: line) }
      else if replacementString.contains(where: \.isNewline) || replacementString.count > 1 { step = .other }
      else { step = .typing(line: line) }
      return super.shouldChangeText(in: place, replacementString: replacementString)
    }
    // Joining with a drawn neighbor, as Backspace at the start of a line does.
    // Take only the line break: what else AppKit would include is drawn text,
    // and could be a whole formula.
    var start = point(at: place.location), end = point(at: place.upperBound)
    if start.line < active.lowerBound {
      start = edit.text.clamp(TextPoint(line: active.lowerBound - 1, offset: .max))
    }
    if end.line > active.upperBound { end = TextPoint(line: active.upperBound + 1, offset: 0) }
    let caret = edit.replace(TextSpan(start, end), with: replacementString)
    redraw(selecting: TextSpan(caret: caret))
    return false
  }

  /// Read the active lines back out of the storage after the system edited it.
  override func didChangeText() {
    super.didChangeText()
    guard !isUpdating, let edit, let active else { return }
    isUpdating = true
    findStarts()
    let upper = active.upperBound + starts.count - edit.text.lines.count
    guard upper >= active.lowerBound, upper < starts.count else {
      isUpdating = false
      return redraw(selecting: edit.selection)
    }
    let now = active.lowerBound...upper
    edit.replace(active, with: now.map { ownStorage.mutableString.substring(with: range(ofLine: $0)) }, step: step)
    self.active = now
    if !hasMarkedText() {
      ownStorage.beginEditing()
      for line in now {
        let styled = drawn(line), start = range(ofLine: line).location
        styled.enumerateAttributes(in: NSRange(location: 0, length: styled.length)) { attributes, part, _ in
          ownStorage.setAttributes(attributes, range: NSRange(location: start + part.location, length: part.length))
        }
        layOut(line)
      }
      ownStorage.endEditing()
      typingAttributes = Self.sourceAttributes
    }
    step = .other
    isUpdating = false
    span = nil
    needsDisplay = true
  }

  override func insertText(_ string: Any, replacementRange: NSRange) {
    let text = (string as? NSAttributedString)?.string ?? string as? String ?? ""
    column = nil
    // Clipboard text can use legacy CR or Unicode breaks. Normalize input
    // here, independently of the engine's LF-based suggestion offsets.
    let normalized = text.split(omittingEmptySubsequences: false, whereSeparator: \.isNewline).joined(separator: "\n")
    super.insertText(normalized, replacementRange: replacementRange)
    settle()
  }

  override func insertLineBreak(_ sender: Any?) { insertNewline(sender) }

  // Plain text only, whatever the other app offers.
  override var readablePasteboardTypes: [NSPasteboard.PasteboardType] { [.string] }
  override var acceptableDragTypes: [NSPasteboard.PasteboardType] { [] }
  override func paste(_ sender: Any?) {
    guard active != nil, let text = NSPasteboard.general.string(forType: .string) else { return }
    insertText(text, replacementRange: selectedRange())
    scrollRangeToVisible(selectedRange())
  }
  override func pasteAsRichText(_ sender: Any?) { paste(sender) }
  override func pasteAsPlainText(_ sender: Any?) { paste(sender) }
  override func changeFont(_ sender: Any?) {}

  @objc func undo(_ sender: Any?) { travel { $0.undo() } }
  @objc func redo(_ sender: Any?) { travel { $0.redo() } }
  private func travel(_ move: (PageEdit) -> Void) {
    guard let edit else { return }
    move(edit)
    redraw(selecting: edit.selection)
    if active != nil { scrollRangeToVisible(selectedRange()) }
  }
  override func validateUserInterfaceItem(_ item: NSValidatedUserInterfaceItem) -> Bool {
    switch item.action {
    case #selector(undo(_:)): edit?.canUndo ?? false
    case #selector(redo(_:)): edit?.canRedo ?? false
    default: super.validateUserInterfaceItem(item)
    }
  }

  // MARK: Keys

  /// Shift moves, with the plain move each is made of.
  private static let extending: [Selector: Selector] = [
    #selector(moveUpAndModifySelection(_:)): #selector(moveUp(_:)),
    #selector(moveDownAndModifySelection(_:)): #selector(moveDown(_:)),
    #selector(moveLeftAndModifySelection(_:)): #selector(moveLeft(_:)),
    #selector(moveRightAndModifySelection(_:)): #selector(moveRight(_:)),
    #selector(moveWordLeftAndModifySelection(_:)): #selector(moveWordLeft(_:)),
    #selector(moveWordRightAndModifySelection(_:)): #selector(moveWordRight(_:)),
    #selector(moveToLeftEndOfLineAndModifySelection(_:)): #selector(moveToLeftEndOfLine(_:)),
    #selector(moveToRightEndOfLineAndModifySelection(_:)): #selector(moveToRightEndOfLine(_:)),
    #selector(moveToBeginningOfDocumentAndModifySelection(_:)): #selector(moveToBeginningOfDocument(_:)),
    #selector(moveToEndOfDocumentAndModifySelection(_:)): #selector(moveToEndOfDocument(_:)),
  ]

  override func doCommand(by selector: Selector) {
    let extends = Self.extending[selector]
    let isVertical = [#selector(moveUp(_:)), #selector(moveDown(_:))].contains(extends ?? selector)
    guard active != nil else { return super.doCommand(by: selector) }
    let goal = isVertical ? column ?? horizontalPlace(of: location(of: caretPoint)) : nil
    let before = caretPoint
    if let extends { extend(extends) } else { super.doCommand(by: selector) }
    settle()
    column = goal
    // At the first or last line the caret goes to the end, not to the column.
    if let goal, active != nil, caretPoint.line != before.line { moveCaret(toColumn: goal) }
  }

  private var caretPoint: TextPoint { span?.head ?? point(at: selectedRange().location) }

  private func horizontalPlace(of location: Int) -> CGFloat {
    guard let layoutManager, let textContainer, ownStorage.length > 0 else { return 0 }
    layoutManager.ensureLayout(for: textContainer)
    // Measure from the character before, unless the caret starts a line.
    let follows = location > 0 && !starts.contains(location)
    let glyphs = layoutManager.glyphRange(
      forCharacterRange: NSRange(location: follows ? location - 1 : min(location, ownStorage.length - 1), length: 1), actualCharacterRange: nil)
    let rect = layoutManager.boundingRect(forGlyphRange: glyphs, in: textContainer)
    return follows ? rect.maxX : 0
  }

  /// Slide the caret along its row to the column the user started from.
  private func moveCaret(toColumn goal: CGFloat) {
    guard let layoutManager, let textContainer, let edit else { return }
    let head = caretPoint, place = location(of: head), line = range(ofLine: head.line)
    guard line.length > 0 else { return }
    let glyph = layoutManager.glyphIndexForCharacter(at: min(place, line.upperBound - 1))
    let row = layoutManager.lineFragmentRect(forGlyphAt: glyph, effectiveRange: nil)
    var part: CGFloat = 0
    let found = layoutManager.characterIndex(
      for: NSPoint(x: goal, y: row.minY + 1), in: textContainer, fractionOfDistanceBetweenInsertionPoints: &part)
    let target = min(max(found + (part > 0.5 ? 1 : 0), line.location), line.upperBound)
    let moved = TextPoint(line: head.line, offset: target - line.location)
    let now = selectedRange().length > 0 || span?.anchor != head ? TextSpan(span?.anchor ?? head, moved) : TextSpan(caret: moved)
    span = now
    edit.selection = now
    isUpdating = true
    let start = location(of: now.start)
    setSelectedRange(NSRange(location: start, length: location(of: now.end) - start))
    isUpdating = false
  }

  /// Move only the far end of the selection.
  private func extend(_ move: Selector) {
    let selected = selectedRange()
    var current = TextSpan(point(at: selected.location), point(at: selected.upperBound))
    if let span, span.start == current.start, span.end == current.end { current = span }
    isUpdating = true
    setSelectedRange(NSRange(location: location(of: current.head), length: 0))
    super.doCommand(by: move)
    let head = point(at: selectedRange().location)
    isUpdating = false
    let extended = TextSpan(current.anchor, head)
    activate(extended.lines, selecting: extended)
    scrollRangeToVisible(NSRange(location: location(of: head), length: 0))
  }

  override func cancelOperation(_ sender: Any?) { endEditing() }
  override func complete(_ sender: Any?) { endEditing() }

  override func keyDown(with event: NSEvent) {
    guard active == nil, let edit else { return super.keyDown(with: event) }
    guard event.modifierFlags.intersection([.command, .control, .option]).isEmpty else { return super.keyDown(with: event) }
    switch event.specialKey {
    case .leftArrow, .pageUp: onTurnPage(-1)
    case .rightArrow, .pageDown: onTurnPage(1)
    case .upArrow, .downArrow, .carriageReturn, .enter:
      if edit.text.doubtCount > 0 { goToNextDoubt() } else { beginEditing(at: TextPoint(line: 0, offset: 0)) }
    case .tab: window?.selectNextKeyView(self)
    case .backTab: window?.selectPreviousKeyView(self)
    case nil where edit.text.isBlank && event.keyCode != 53:
      // Nothing to click on an empty page: just type.
      beginEditing(at: TextPoint(line: 0, offset: 0))
      super.keyDown(with: event)
    default: break
    }
  }

  // MARK: Mouse

  override func mouseDown(with event: NSEvent) {
    guard edit != nil else { return }
    window?.makeFirstResponder(self)
    // Lines change only when the button is up. Text that moves under a drag
    // can't be selected.
    column = nil
    isTracking = true
    super.mouseDown(with: event)
    isTracking = false
    openSelectedLines()
  }

  /// The mouse button came up: show the source of the lines it chose.
  func openSelectedLines() {
    let selected = selectedRange()
    let span = TextSpan(point(at: selected.location), point(at: selected.upperBound))
    edit?.endUndoGroup()
    if active == nil || span.lines != active { activate(span.lines, selecting: span) } else { settle() }
  }

  override func updateTrackingAreas() {
    super.updateTrackingAreas()
    for area in trackingAreas where area.owner === self && area.userInfo?["reason"] != nil { removeTrackingArea(area) }
    addTrackingArea(NSTrackingArea(
      rect: .zero, options: [.mouseMoved, .mouseEnteredAndExited, .activeInKeyWindow, .inVisibleRect],
      owner: self, userInfo: ["reason": true]))
  }
  override func mouseMoved(with event: NSEvent) {
    super.mouseMoved(with: event)
    let place = convert(event.locationInWindow, from: nil)
    let doubtful = edit?.text.lines.indices.filter { edit!.text.lines[$0].doubt != nil && $0 < starts.count } ?? []
    hover(doubtful.first { frame(ofLine: $0).insetBy(dx: -Self.gap, dy: -2).contains(place) })
  }
  override func mouseExited(with event: NSEvent) { super.mouseExited(with: event); hover(nil) }
  func hover(_ line: Int?) {
    guard line != hovered else { return }
    hovered = line
    needsDisplay = true
  }

  // MARK: Doubtful lines

  private static func reason(_ doubt: PageText.Doubt) -> NSAttributedString {
    let font = Theme.figtree(12, weight: 400)
    let text = NSMutableAttributedString(string: doubt.reasons.joined(separator: ". "), attributes: [.font: font, .foregroundColor: Theme.check])
    let read = doubt.readAs.filter { !$0.isEmpty }.joined(separator: " / ")
    if !read.isEmpty {
      text.append(NSAttributedString(string: (text.length > 0 ? "   " : "") + "First read: \(read)", attributes: [.font: font, .foregroundColor: Theme.muted]))
    }
    return text
  }

  override func drawBackground(in rect: NSRect) {
    super.drawBackground(in: rect)
    guard let edit, starts.count == edit.text.lines.count else { return }
    for line in edit.text.lines.indices {
      guard let doubt = edit.text.lines[line].doubt else { continue }
      let frame = frame(ofLine: line)
      Theme.tint(Theme.check).setFill()
      // The minimum line height adds its space above the letters, so the tint
      // sits a little low to look centered on them.
      let tint = NSRect(x: frame.minX - 8, y: frame.minY + 2, width: frame.width + 16, height: frame.height + 2)
      NSBezierPath(roundedRect: tint, xRadius: 4, yRadius: 4).fill()
      let isCurrent = active?.contains(line) ?? false
      guard isCurrent || line == hovered else { continue }
      let below = NSRect(x: frame.minX, y: frame.maxY + 7, width: frame.width, height: spacing(after: line) - Self.gap)
      Self.reason(doubt).draw(with: below, options: [.usesLineFragmentOrigin, .truncatesLastVisibleLine])
    }
  }

  // MARK: Size

  /// Keep a readable width and a margin, whatever the plane's width.
  override func setFrameSize(_ newSize: NSSize) {
    let side = max(Self.margin, min((newSize.width - Self.maxWidth) / 2, 64))
    let inset = NSSize(width: side, height: Self.margin)
    if textContainerInset != inset { textContainerInset = inset }
    let column = min(newSize.width - 2 * side, Self.maxWidth)
    if let textContainer, textContainer.size.width != column {
      textContainer.size = NSSize(width: column, height: .greatestFiniteMagnitude)
    }
    super.setFrameSize(newSize)
    guard abs(newSize.width - drawnWidth) > 0.5 else { return }
    drawnWidth = newSize.width
    if let active, edit != nil { for line in active where line < starts.count { layOut(line) } }
    needsDisplay = true
  }
}
