import Foundation
import Observation

/// One page's text while its note is open: what the user typed, where it
/// started, and how to undo it.
@MainActor @Observable final class PageEdit {
  /// Newer text that arrived while the user had work of their own here. Theirs
  /// stays; this waits until they ask for it.
  struct Offer: Equatable {
    enum Reason { case betterTranscription, pageChanged }
    var text: PageText
    var reason: Reason
  }
  /// Edits of the same kind on the same line undo together.
  enum Step: Equatable { case typing(line: Int), deleting(line: Int), other }

  let pageNumber: Int
  private(set) var text: PageText
  private(set) var isEdited = false
  private(set) var offer: Offer?
  /// Goes up when the text changes other than by typing, so the view redraws it.
  private(set) var revision = 0
  /// The text the page came with. `isEdited` compares against it.
  @ObservationIgnored private(set) var start: String
  @ObservationIgnored private var sha: String
  /// The page the user's text was typed against. It stays behind `sha` until
  /// they have dealt with a changed page, so a restart still tells them.
  @ObservationIgnored private var typedAgainst: String
  /// The caret, or nil when nobody is typing here.
  @ObservationIgnored var selection: TextSpan? {
    didSet { if selection == nil, oldValue != nil { stoppedTyping() } }
  }
  @ObservationIgnored var onChange: () -> Void = {}

  private struct Moment { var text: PageText; var selection: TextSpan? }
  @ObservationIgnored private var undoStack: [Moment] = []
  @ObservationIgnored private var redoStack: [Moment] = []
  @ObservationIgnored private var lastStep: (step: Step, time: Date)?

  init(_ page: Page, draft: Draft? = nil) {
    let fresh = page.startingText
    pageNumber = page.pageNumber
    sha = page.textSha256
    typedAgainst = draft?.sha ?? page.textSha256
    text = fresh
    start = fresh.string
    guard let draft, draft.text != start else { typedAgainst = sha; return }
    text = PageText(draft.text, flags: draft.flags)
    if draft.sha != page.textSha256 {
      offer = Offer(text: fresh, reason: .pageChanged)
    } else if draft.start != start {
      offer = Offer(text: fresh, reason: .betterTranscription)
      start = draft.start
    }
    isEdited = text.string != start
  }

  var draft: Draft {
    Draft(pageNumber: pageNumber, sha: typedAgainst, start: start, text: text.string, flags: text.flags)
  }

  // MARK: Editing

  func replace(_ lines: ClosedRange<Int>, with texts: [String], step: Step, now: Date = Date()) {
    remember(step, now)
    text.replace(lines, with: texts)
    changed()
  }

  @discardableResult
  func replace(_ span: TextSpan, with string: String) -> TextPoint {
    remember(.other, Date())
    let caret = text.replace(span, with: string)
    changed()
    return caret
  }

  /// The caret went elsewhere, so what's typed next undoes on its own.
  func endUndoGroup() { lastStep = nil }

  var canUndo: Bool { !undoStack.isEmpty }
  var canRedo: Bool { !redoStack.isEmpty }
  func undo() { travel(from: &undoStack, to: &redoStack) }
  func redo() { travel(from: &redoStack, to: &undoStack) }

  private func travel(from: inout [Moment], to: inout [Moment]) {
    guard let moment = from.popLast() else { return }
    to.append(Moment(text: text, selection: selection))
    text = moment.text
    selection = moment.selection ?? selection
    lastStep = nil
    revision += 1
    changed()
  }

  private func remember(_ step: Step, _ now: Date) {
    defer { lastStep = (step, now) }
    if let lastStep, step != .other, lastStep.step == step, now.timeIntervalSince(lastStep.time) < 1 { return }
    undoStack.append(Moment(text: text, selection: selection))
    if undoStack.count > 300 { undoStack.removeFirst() }
    redoStack = []
  }

  private func changed() {
    let edited = text.string != start
    if edited != isEdited { isEdited = edited }
    onChange()
  }

  // MARK: Text from elsewhere

  /// The page was read again. Untouched text follows it; the user's own stays.
  func receive(_ page: Page) {
    let fresh = page.startingText
    let pageChanged = page.textSha256 != sha
    sha = page.textSha256
    if !isEdited {
      if fresh == PageText(start, flags: text.flags) { return }
      if selection == nil { adopt(fresh) }
      else { offer = Offer(text: fresh, reason: pageChanged ? .pageChanged : .betterTranscription) }
    } else if fresh.string == text.string {
      adopt(fresh)
    } else if pageChanged {
      // Compare with what is really saved now, so this still counts as unsaved.
      start = fresh.string
      isEdited = true
      offer = Offer(text: fresh, reason: .pageChanged)
      onChange()
    } else if fresh.string != start {
      offer = Offer(text: fresh, reason: .betterTranscription)
    }
  }

  /// This page's text was saved. Anything typed since stays, on top of it.
  func saved(_ page: Page, sent: String) {
    sha = page.textSha256
    typedAgainst = sha
    offer = nil
    if text.string == sent { adopt(page.startingText) }
    else { start = page.startingText.string; changed() }
  }

  /// Swap in the newer text. Undo brings the user's own back.
  func takeOffer() {
    guard let offer else { return }
    remember(.other, Date())
    self.offer = nil
    typedAgainst = sha
    start = offer.text.string
    text = offer.text
    selection = nil
    revision += 1
    changed()
  }

  private func adopt(_ fresh: PageText) {
    // Undo would otherwise bring back text from a page that no longer exists.
    if fresh.string != text.string { undoStack = []; redoStack = []; selection = nil }
    offer = nil
    typedAgainst = sha
    start = fresh.string
    text = fresh
    revision += 1
    changed()
  }

  /// Newer text that waited only for the caret can come in now.
  private func stoppedTyping() {
    lastStep = nil
    if !isEdited, let offer { adopt(offer.text) }
  }
}
