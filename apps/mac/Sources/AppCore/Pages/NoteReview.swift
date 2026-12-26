import AppKit
import Observation

/// Checking one note's pages: which page is open, what was typed on each, and
/// saving them.
@MainActor @Observable final class NoteReview {
  let noteID: String
  private(set) var pages: [Page] = []
  private(set) var index = 0
  private(set) var loadFailure: String?
  private(set) var isLoaded = false
  /// Pages the user confirmed whose save hasn't come back yet.
  private(set) var saving: Set<Int> = []
  /// Unsaved typing, by page number.
  private(set) var unsaved: Set<Int> = []

  @ObservationIgnored private let app: AppModel
  @ObservationIgnored private let engine: Engine
  @ObservationIgnored private let drafts: DraftStore
  @ObservationIgnored private var edits: [Int: PageEdit] = [:]
  @ObservationIgnored private var draftTimer: Task<Void, Never>?
  @ObservationIgnored private var undrafted: Set<Int> = []
  @ObservationIgnored private var isReloading = false
  @ObservationIgnored private var reloadAgain = false
  @ObservationIgnored private var saveCount = 0
  @ObservationIgnored private var quitting: NSObjectProtocol?
  /// Where the user was in each project's notes, for as long as the app runs.
  private static var lastPage: [String: Int] = [:]

  init(app: AppModel, noteID: String, draftRoot: URL? = nil) {
    self.app = app
    self.noteID = noteID
    engine = app.engine
    drafts = DraftStore(root: draftRoot ?? DraftStore.root(isDemo: app.isDemo), project: app.engine.project, noteID: noteID)
  }

  isolated deinit { if let quitting { NotificationCenter.default.removeObserver(quitting) } }

  // MARK: Pages

  var page: Page? { pages.indices.contains(index) ? pages[index] : nil }
  var edit: PageEdit? { page.map(edit(for:)) }

  /// Check disk before choosing the initial tab, even for an all-checked note.
  func discoverDrafts() {
    guard !isLoaded else { return }
    unsaved = Set(drafts.load().keys)
  }

  /// The engine already counts drafts on failed and unchecked pages.
  var additionalChecks: Int {
    if !isLoaded { return unsaved.count }
    return pages.count { !$0.needsYou && unsaved.contains($0.pageNumber) }
  }

  /// Unsaved typing counts: a page isn't settled until it is saved.
  func needsUser(_ page: Page) -> Bool {
    !saving.contains(page.pageNumber) && (page.needsYou || unsaved.contains(page.pageNumber))
  }
  var allChecked: Bool { !pages.contains(where: needsUser) }
  /// Whether this note ever needed checking. Typed notes don't.
  var hasCheckedPages: Bool { !saving.isEmpty || pages.contains { $0.state == .checked } }

  /// The next page that needs the user, wrapping around to earlier ones.
  var nextNeedingUser: Int? {
    let order = Array(pages.indices.dropFirst(index + 1)) + Array(pages.indices.prefix(index))
    return order.first { needsUser(pages[$0]) }
  }

  func edit(for page: Page) -> PageEdit {
    if let edit = edits[page.pageNumber] { return edit }
    return track(PageEdit(page))
  }

  private func track(_ edit: PageEdit) -> PageEdit {
    let number = edit.pageNumber
    edits[number] = edit
    edit.onChange = { [weak self] in self?.edited(number) }
    return edit
  }

  func open(_ newIndex: Int) {
    guard pages.indices.contains(newIndex), newIndex != index else { return }
    edit?.selection = nil
    keepDrafts()
    index = newIndex
    Self.lastPage[drafts.folder.path] = newIndex
  }
  func step(_ distance: Int) { open(min(max(index + distance, 0), pages.count - 1)) }
  func openNextNeedingUser() { if let next = nextNeedingUser { open(next) } }

  // MARK: Loading

  /// Read the pages again. Safe to call at any time: what the user typed stays,
  /// and calls that arrive together become one.
  func reload() async {
    if isReloading { reloadAgain = true; return }
    isReloading = true
    defer { isReloading = false }
    repeat {
      reloadAgain = false
      let savesBefore = saveCount
      do {
        let fresh = try await engine.pages(of: noteID).pages
        // A save in the meantime makes this answer out of date for that page.
        if savesBefore != saveCount { reloadAgain = true; continue }
        adopt(fresh)
        loadFailure = nil
      } catch {
        if !isLoaded { loadFailure = error.localizedDescription }
      }
    } while reloadAgain
  }

  private func adopt(_ fresh: [Page]) {
    let old = Dictionary(pages.map { ($0.pageNumber, $0) }, uniquingKeysWith: { $1 })
    let merged = fresh.map { saving.contains($0.pageNumber) ? old[$0.pageNumber] ?? $0 : $0 }
    let isFirst = pages.isEmpty && !merged.isEmpty
    if merged != pages { pages = merged }
    if isFirst {
      quitting = NotificationCenter.default.addObserver(
        forName: NSApplication.willTerminateNotification, object: nil, queue: .main
      ) { [weak self] _ in MainActor.assumeIsolated { self?.keepDrafts() } }
      restoreDrafts()
      let first = Self.lastPage[drafts.folder.path].flatMap { pages.indices.contains($0) ? $0 : nil }
      index = first ?? pages.firstIndex(where: needsUser) ?? 0
    } else {
      index = min(index, max(pages.count - 1, 0))
      for page in pages where !saving.contains(page.pageNumber) {
        edits[page.pageNumber]?.receive(page, isOpen: page.pageNumber == self.page?.pageNumber)
      }
    }
    isLoaded = true
  }

  private func restoreDrafts() {
    unsaved = []
    let found = drafts.load()
    for page in pages {
      guard let draft = found[page.pageNumber] else { continue }
      if draft.text == page.startingText.string { drafts.remove(page.pageNumber); continue }
      let edit = track(PageEdit(page, draft: draft))
      if edit.isEdited { unsaved.insert(page.pageNumber) }
    }
  }

  // MARK: Drafts

  private func edited(_ number: Int) {
    guard let edit = edits[number] else { return }
    if edit.isEdited != unsaved.contains(number) {
      if edit.isEdited { unsaved.insert(number) } else { unsaved.remove(number) }
    }
    undrafted.insert(number)
    guard draftTimer == nil else { return }
    // At most this much typing is at risk if the Mac loses power.
    draftTimer = Task { [weak self] in
      try? await Task.sleep(for: .milliseconds(400))
      self?.writeDrafts()
    }
  }

  private func writeDrafts() {
    draftTimer?.cancel()
    draftTimer = nil
    for number in undrafted {
      guard let edit = edits[number] else { continue }
      if edit.isEdited { drafts.write(edit.draft) } else { drafts.remove(number) }
    }
    undrafted = []
  }

  /// Put everything typed on disk now, and wait for it.
  func keepDrafts() {
    guard !undrafted.isEmpty else { return }
    writeDrafts()
    drafts.flush()
  }

  // MARK: Saving

  /// The user has seen this page and its text is right. Moves on at once; the
  /// save finishes behind them, and the draft stays until it has.
  @discardableResult
  func confirm() -> Task<Void, Never>? {
    guard let page else { return nil }
    guard needsUser(page) else { openNextNeedingUser(); return nil }
    let edit = edit(for: page), sent = edit.text.string, number = page.pageNumber
    let wasEdited = edit.isEdited
    let submitted = edit.draft
    edit.selection = nil
    keepDrafts()
    saving.insert(number)
    openNextNeedingUser()
    // Cover the gap between the click and the task starting its engine call.
    Engine.pendingWrites.enter()
    return Task {
      defer { Engine.pendingWrites.leave() }
      do {
        let saved = try await engine.save(page, of: noteID, text: sent)
        saveCount += 1
        saving.remove(number)
        if let place = pages.firstIndex(where: { $0.pageNumber == number }) { pages[place] = saved }
        edit.saved(saved, sent: sent)
        // saved() triggers onChange too. Do not let the ordinary undo
        // cleanup erase a different visit's draft when the timer fires.
        if !edit.isEdited {
          undrafted.remove(number)
          drafts.removeIfUnchanged(submitted)
        } else {
          writeDrafts()
        }
        await app.refresh()
      } catch {
        saving.remove(number)
        if (error as? EngineError)?.code == "changed" {
          await reload()
          app.say(wasEdited
            ? "Page \(number) changed before it was saved. Your text is still there."
            : "Page \(number) changed before it was saved. Please check it again.")
        } else {
          let name = app.note(noteID)?.name ?? noteID
          app.toast = Toast(message: "Couldn't save page \(number) of \(name). \(error.localizedDescription)", isError: true)
        }
      }
    }
  }
}
