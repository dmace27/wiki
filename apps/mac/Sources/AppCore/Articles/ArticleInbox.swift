import AppKit
import Observation

/// The articles waiting for a yes, and everything the user has done with them.
///
/// The app owns this, not the screen: which articles were read, and a discard
/// that can still be undone, must survive looking at something else for a while.
@MainActor @Observable final class ArticleInbox {
  /// Everything the engine says is waiting, in its order.
  private(set) var articles: [NewArticle] = []
  private(set) var loaded = false
  private(set) var loadFailure: String?
  private(set) var selectedID: String?
  /// Whether changes to an existing article are marked in the text.
  var marksChanges = true
  /// Discarded, but still possible to undo. The engine doesn't know yet.
  private(set) var discarded: [NewArticle] = []
  /// Sent to the engine, not answered yet. Hidden, because it nearly always works.
  private(set) var adding: Set<String> = []
  private(set) var addedCount = 0

  /// Why adding an article failed, shown with the article.
  private var failures: [String: String] = [:]
  /// Articles replaced by a newer version while they were being read or added.
  private var changed: Set<String> = []
  private var read: Set<Reading> = []
  /// Added or discarded for good. An answer that was already on its way must
  /// not bring one of these back.
  private var settled: Set<String> = []

  /// What the user sees of an article. A token can change while this doesn't.
  private struct Reading: Hashable {
    var id: String, title: String, path: String, markdown: String?, before: String?
    init(_ article: NewArticle) {
      id = article.proposalId
      title = article.title
      path = article.path
      markdown = article.markdown
      before = article.before
    }
  }

  @ObservationIgnored private weak var app: AppModel?
  /// The project these articles belong to, kept so that a delayed discard goes
  /// to the right one even after the user opens another.
  @ObservationIgnored private var engine: Engine
  @ObservationIgnored private var isOnScreen = false
  @ObservationIgnored private var lookTask: Task<Void, Never>?
  @ObservationIgnored private var undoTask: Task<Void, Never>?
  @ObservationIgnored private var undoToast: UUID?
  /// Engine calls that must finish before the app may quit.
  @ObservationIgnored private let unfinished = DispatchGroup()
  @ObservationIgnored private var quitObserver: NSObjectProtocol?

  /// How long an article is on screen before it counts as read, so that moving
  /// through the list with the arrow keys doesn't count.
  @ObservationIgnored var readingTime = Duration.seconds(1)
  /// A little longer than a toast stays, so its Undo always works.
  @ObservationIgnored var undoTime = Duration.seconds(5)
  /// An article in a window behind another app isn't being read.
  @ObservationIgnored var userIsHere: @MainActor () -> Bool = { NSApplication.shared.isActive }

  init(app: AppModel) {
    self.app = app
    engine = app.engine
    quitObserver = NotificationCenter.default.addObserver(
      forName: NSApplication.willTerminateNotification, object: nil, queue: nil
    ) { [weak self] _ in MainActor.assumeIsolated { self?.finishBeforeQuitting() } }
  }

  deinit { if let quitObserver { NotificationCenter.default.removeObserver(quitObserver) } }

  // MARK: What to show

  /// Articles in the list: waiting, and not just added or discarded.
  var waiting: [NewArticle] { articles.filter { !isHidden($0.proposalId) } }
  var selected: NewArticle? { waiting.first { $0.proposalId == selectedID } }
  /// What "Add 3 read articles" adds.
  var readArticles: [NewArticle] { waiting.filter { isRead($0) && $0.canBeAdded } }

  func isRead(_ article: NewArticle) -> Bool { read.contains(Reading(article)) }
  func failure(of article: NewArticle) -> String? { failures[article.proposalId] }
  func wasReplaced(_ article: NewArticle) -> Bool { changed.contains(article.proposalId) }

  /// What the sidebar counts. The project's status still has an article that
  /// was just added or discarded; to the user it is already gone.
  var waitingCount: Int { app?.status?.newArticles.count { !isHidden($0.proposalId) } ?? 0 }

  private func isHidden(_ id: String) -> Bool {
    adding.contains(id) || settled.contains(id) || discarded.contains { $0.proposalId == id }
  }

  // MARK: Loading

  /// Ask the engine what is waiting. Safe to call at any time.
  func load(reportFailure: Bool = false) async {
    guard let app else { return }
    if engine !== app.engine { startOver(with: app.engine) }
    let asked = engine
    do {
      let fresh = try await asked.newArticles()
      if asked === engine { merge(fresh) }
    } catch {
      guard asked === engine else { return }
      // Background refreshes stay quiet while the existing list is usable.
      if reportFailure || articles.isEmpty { loadFailure = error.localizedDescription }
      loaded = true
    }
  }

  private func startOver(with engine: Engine) {
    commitDiscards()
    self.engine = engine
    articles = []
    loaded = false
    selectedID = nil
    addedCount = 0
    adding = []
    failures = [:]
    changed = []
    read = []
    settled = []
  }

  private func merge(_ fresh: [NewArticle]) {
    let position = waiting.firstIndex { $0.proposalId == selectedID }
    if let old = selected, let new = fresh.first(where: { $0.proposalId == old.proposalId }), Reading(old) != Reading(new) {
      changed.insert(new.proposalId)
      failures[new.proposalId] = nil
    }
    if fresh != articles { articles = fresh }
    loaded = true
    loadFailure = nil
    // The selected article can disappear, for example when it was added from
    // the command line. Stay at the same place in the list.
    if selected == nil { select(at: position ?? 0) } else { startLooking() }
  }

  // MARK: Reading

  func select(_ id: String) {
    guard id != selectedID, waiting.contains(where: { $0.proposalId == id }) else { return }
    if let selectedID { changed.remove(selectedID) }
    selectedID = id
    marksChanges = true
    startLooking()
  }

  /// Move through the list with the arrow keys. False at either end.
  @discardableResult func step(_ offset: Int) -> Bool {
    let list = waiting
    guard let index = list.firstIndex(where: { $0.proposalId == selectedID }), list.indices.contains(index + offset) else { return false }
    select(list[index + offset].proposalId)
    return true
  }

  private func select(at index: Int) {
    let list = waiting
    selectedID = nil
    guard !list.isEmpty else { return }
    select(list[min(max(index, 0), list.count - 1)].proposalId)
  }

  /// The screen appeared or went away.
  func setOnScreen(_ onScreen: Bool) {
    isOnScreen = onScreen
    if onScreen { startLooking() } else { lookTask?.cancel(); lookTask = nil }
  }

  /// Count the selected article as read once it has been on screen for a moment.
  /// Runs once per article, and again when the user comes back to the app.
  func startLooking() {
    lookTask?.cancel()
    lookTask = nil
    guard isOnScreen, let article = selected, !isRead(article) else { return }
    lookTask = Task { [weak self, readingTime] in
      try? await Task.sleep(for: readingTime)
      guard !Task.isCancelled, let self, isOnScreen, userIsHere(), let now = selected, Reading(now) == Reading(article) else { return }
      read.insert(Reading(article))
    }
  }

  // MARK: Adding

  /// Add the article on screen, exactly as shown, and move on to the next one.
  @discardableResult func addSelected() -> Task<Void, Never>? { selected.flatMap { add([$0]) } }
  @discardableResult func addRead() -> Task<Void, Never>? { add(readArticles) }

  /// `requested` holds the articles as the user saw them, tokens included. The
  /// engine refuses one whose token is out of date.
  private func add(_ requested: [NewArticle]) -> Task<Void, Never>? {
    let requested = requested.filter(\.canBeAdded)
    guard !requested.isEmpty else { return nil }
    let ids = Set(requested.map(\.proposalId))
    for id in ids { failures[id] = nil }
    moveOn { adding.formUnion(ids) }
    let engine = engine
    let call = beforeQuitting { try await engine.add(requested) }
    return Task { await finishAdding(requested, await call.result, from: engine) }
  }

  private func finishAdding(_ requested: [NewArticle], _ outcome: Result<[AddResults.Item], Error>, from engine: Engine) async {
    guard engine === self.engine else { return }
    var problems: [String: String] = [:]
    for article in requested {
      let id = article.proposalId
      switch outcome {
      case .failure(let error): problems[id] = error.localizedDescription
      case .success(let results):
        let result = results.first { $0.proposalId == id }
        if result?.added == true {
          settled.insert(id)
          adding.remove(id)
          addedCount += 1
        } else {
          problems[id] = result?.error ?? "This article wasn't added. Try again."
        }
      }
    }
    articles.removeAll { settled.contains($0.proposalId) }
    if !problems.isEmpty {
      // Look at what is there now before showing a failed article again, so an
      // out-of-date version is never offered twice.
      await load()
      guard engine === self.engine else { return }
      showFailures(problems, of: requested)
    }
    await app?.refresh()
  }

  private func showFailures(_ problems: [String: String], of requested: [NewArticle]) {
    adding.subtract(problems.keys)
    for old in requested {
      guard let problem = problems[old.proposalId],
        let now = articles.first(where: { $0.proposalId == old.proposalId }) else { continue }
      if now.token != old.token || Reading(now) != Reading(old) {
        changed.insert(now.proposalId)
        read.remove(Reading(now))
      } else {
        failures[now.proposalId] = problem
      }
    }
    let failed = waiting.filter { problems[$0.proposalId] != nil }
    guard let first = failed.first else { return }
    if selected == nil { select(first.proposalId) }
    // The user is usually reading something else by now. Tell them, don't move them.
    if isOnScreen, first.proposalId == selectedID { return }
    report(failed.count == 1 ? "\(first.title) wasn't added." : "\(failed.count) articles weren't added.", about: first)
  }

  private func report(_ message: String, about article: NewArticle) {
    app?.toast = Toast(message: message, isError: true, action: ("Show", { [weak self] in
      self?.app?.selection = .newArticles
      self?.select(article.proposalId)
    }))
  }

  // MARK: Discarding

  /// Hide the article now and tell the engine once it can't be undone anymore.
  func discardSelected() {
    guard let article = selected else { return }
    moveOn { discarded.append(article) }
    undoTask?.cancel()
    undoTask = Task { [weak self, undoTime] in
      try? await Task.sleep(for: undoTime)
      if !Task.isCancelled { self?.commitDiscards() }
    }
    app?.toast = Toast(
      message: discarded.count == 1 ? "Discarded \(article.title)" : "Discarded \(discarded.count) articles",
      action: ("Undo", { [weak self] in self?.undoDiscard() }))
    undoToast = app?.toast?.id
  }

  /// Bring back everything discarded in the last few seconds.
  func undoDiscard() {
    undoTask?.cancel()
    undoTask = nil
    clearUndoToast()
    let last = discarded.last?.proposalId
    discarded = []
    if let last { select(last) }
  }

  /// The offer to undo must never outlive the ability to.
  private func clearUndoToast() {
    if let undoToast, app?.toast?.id == undoToast { app?.toast = nil }
    undoToast = nil
  }

  @discardableResult func commitDiscards() -> Task<Void, Never>? {
    undoTask?.cancel()
    undoTask = nil
    clearUndoToast()
    guard !discarded.isEmpty else { return nil }
    let engine = engine
    let calls = discarded.map { article in
      (article, beforeQuitting { try await engine.discard(article.proposalId) })
    }
    settled.formUnion(discarded.map(\.proposalId))
    articles.removeAll { settled.contains($0.proposalId) }
    discarded = []
    return Task {
      var failed: [(NewArticle, Error)] = []
      for (article, call) in calls {
        if case .failure(let error) = await call.result { failed.append((article, error)) }
      }
      if engine === self.engine, let (article, error) = failed.first {
        settled.subtract(failed.map(\.0.proposalId))
        await load()
        if waiting.contains(where: { $0.proposalId == article.proposalId }) {
          report("\(article.title) wasn't discarded. \(error.localizedDescription)", about: article)
        }
      }
      await app?.refresh()
    }
  }

  /// Hide some articles, then select what comes after the current one, or the
  /// last one when there is nothing after it.
  private func moveOn(hiding hide: () -> Void) {
    let before = waiting
    let index = before.firstIndex { $0.proposalId == selectedID } ?? 0
    hide()
    guard selected == nil else { return }
    let next = before[min(index, before.count)...].first { !isHidden($0.proposalId) } ?? waiting.last
    selectedID = nil
    if let next { select(next.proposalId) }
  }

  // MARK: Quitting

  /// Start an engine call that quitting waits for. It runs off the main thread,
  /// so waiting for it there can't deadlock.
  private func beforeQuitting<T: Sendable>(_ call: @escaping @Sendable () async throws -> T) -> Task<T, Error> {
    unfinished.enter()
    return Task.detached(priority: .userInitiated) { [unfinished] in
      defer { unfinished.leave() }
      return try await call()
    }
  }

  /// Let AppKit keep processing events while a slow vault write finishes.
  func prepareToQuit() -> NSApplication.TerminateReply {
    commitDiscards()
    // Inbox tasks register synchronously, before their engine calls begin.
    // Wait for those first, then drain writes from every project and screen.
    if unfinished.wait(timeout: .now()) == .success,
      Engine.pendingWrites.wait(timeout: .now()) == .success { return .terminateNow }
    unfinished.notify(queue: .main) {
      Engine.pendingWrites.notify(queue: .main) { NSApp.reply(toApplicationShouldTerminate: true) }
    }
    return .terminateLater
  }

  /// Fallback for termination notifications outside the ordinary quit path.
  func finishBeforeQuitting() {
    commitDiscards()
    _ = unfinished.wait(timeout: .now() + 10)
  }
}

extension NewArticle {
  var canBeAdded: Bool { valid && !fileInTheWay && token != nil }
}
