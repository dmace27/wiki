import AppKit
import Foundation
import Testing
@testable import AppCore

/// The demo project with a record of what was asked, and answers a test can
/// replace to stage a failure.
private final class SpyTransport: Transport, @unchecked Sendable {
  struct Call { var method: String; var params: [String: Any] }
  let demo: DemoTransport
  private let lock = NSLock()
  private var recorded: [Call] = []
  private var overrides: [String: ([String: Any]) -> [String: Any]?] = [:]

  init(_ size: DemoTransport.Size) { demo = DemoTransport(size, step: 0) }

  /// Answer `method` with a result, or nil to let the demo answer.
  func override(_ method: String, _ answer: (([String: Any]) -> [String: Any]?)?) { lock.withLock { overrides[method] = answer } }
  func calls(_ method: String) -> [Call] { lock.withLock { recorded.filter { $0.method == method } } }

  func call(_ request: Data) throws -> Data {
    let object = try JSONSerialization.jsonObject(with: request) as! [String: Any]
    let method = object["method"] as! String, params = object["params"] as! [String: Any]
    let override = lock.withLock { recorded.append(Call(method: method, params: params)); return overrides[method] }
    if let answer = override?(params) { return try JSONSerialization.data(withJSONObject: answer) }
    return try demo.call(request)
  }
  func run(_ method: String, _ request: Data) -> AsyncThrowingStream<Data, Error> { demo.run(method, request) }

  /// The waiting articles as JSON, to change and hand back.
  func waiting() -> [[String: Any]] {
    let request = try! JSONSerialization.data(withJSONObject: ["method": "articles.new", "project": "", "params": [String: Any]()])
    let answer = try! JSONSerialization.jsonObject(with: demo.call(request)) as! [String: Any]
    return (answer["result"] as! [String: Any])["articles"] as! [[String: Any]]
  }
}

private func ok(_ result: [String: Any]) -> [String: Any] { ["ok": true, "result": result] }
private func failed(_ code: String, _ message: String) -> [String: Any] { ["ok": false, "error": ["code": code, "message": message]] }

@MainActor private func eventually(_ condition: () -> Bool) async -> Bool {
  for _ in 0..<300 { if condition() { return true }; try? await Task.sleep(for: .milliseconds(10)) }
  return condition()
}

@MainActor @Suite(.serialized) struct ArticleInboxTests {
  private let spy: SpyTransport
  private let app: AppModel
  private var inbox: ArticleInbox { app.inbox }

  init() { (spy, app) = Self.make(.normal) }

  private static func make(_ size: DemoTransport.Size) -> (SpyTransport, AppModel) {
    let spy = SpyTransport(size)
    let app = AppModel(project: URL(fileURLWithPath: "/demo")) { spy }
    app.inbox.userIsHere = { true }
    app.inbox.readingTime = .milliseconds(10)
    app.inbox.undoTime = .seconds(60)
    return (spy, app)
  }

  @Test func explicitRecheckReportsFailureWithoutDroppingTheSelection() async {
    await start()
    let selected = inbox.selectedID
    spy.override("articles.new") { _ in failed("internal", "Check failed.") }
    await inbox.load(reportFailure: true)
    #expect(inbox.loadFailure != nil)
    #expect(inbox.selectedID == selected)
    spy.override("articles.new", nil)
    await inbox.load(reportFailure: true)
    #expect(inbox.loadFailure == nil)
  }

  private func start() async {
    await app.open()
    await inbox.load()
    inbox.setOnScreen(true)
  }
  private var ids: [String] { inbox.waiting.map(\.id) }

  // MARK: Read tracking

  @Test func onlyArticlesOnScreenForAMomentCountAsRead() async throws {
    await start()
    #expect(inbox.readArticles.isEmpty)
    #expect(await eventually { inbox.readArticles.map(\.id) == ["prp_bayes"] })
    inbox.readingTime = .milliseconds(150)
    inbox.step(1)
    inbox.step(1)
    #expect(await eventually { inbox.readArticles.count == 2 })
    #expect(inbox.readArticles.map(\.id) == ["prp_bayes", "prp_ind"], "The one passed over isn't read")
  }

  @Test func nothingIsReadWhileTheUserIsAway() async throws {
    inbox.userIsHere = { false }
    await start()
    try await Task.sleep(for: .milliseconds(60))
    #expect(inbox.readArticles.isEmpty)
    inbox.userIsHere = { true }
    await inbox.load()  // What coming back to the app does.
    #expect(await eventually { inbox.readArticles.count == 1 })
    inbox.setOnScreen(false)
    inbox.step(1)
    try await Task.sleep(for: .milliseconds(60))
    #expect(inbox.readArticles.count == 1)
  }

  @Test func addingReadArticlesLeavesUnreadOnes() async throws {
    await start()
    #expect(await eventually { inbox.readArticles.count == 1 })
    inbox.step(1)
    #expect(await eventually { inbox.readArticles.count == 2 })
    await inbox.addRead()?.value
    #expect(ids == ["prp_ind"])
    #expect(inbox.selectedID == "prp_ind")
    #expect(inbox.addedCount == 2)
    #expect(app.status?.newArticles.count == 1)
  }

  // MARK: Tokens

  @Test func addSendsTheTokenOfTheVersionShown() async throws {
    await start()
    let shown = try #require(inbox.selected)
    await inbox.addSelected()?.value
    let items = try #require(spy.calls("articles.add").first?.params["items"] as? [[String: String]])
    #expect(items == [["proposal_id": shown.proposalId, "token": try #require(shown.token)]])
  }

  @Test func aStaleTokenShowsTheNewVersionUnreadAndCanBeAddedAgain() async throws {
    await start()
    #expect(await eventually { inbox.readArticles.count == 1 })
    var list = spy.waiting()
    list[0]["markdown"] = "# Bayes' rule\n\nWritten again."
    list[0]["token"] = "fresh"
    spy.override("articles.new") { [list] _ in ok(["articles": list]) }
    spy.override("articles.add") { _ in ok(["results": [["proposal_id": "prp_bayes", "added": false, "error": "It changed."]]]) }
    inbox.readingTime = .seconds(60)
    await inbox.addSelected()?.value
    // The user has moved on, so they are told rather than moved.
    #expect(inbox.selectedID == "prp_total")
    #expect(app.toast?.message == "Bayes' rule wasn't added.")
    #expect(ids.first == "prp_bayes")
    #expect(inbox.readArticles.isEmpty)
    app.toast?.action?.run()
    let now = try #require(inbox.selected)
    #expect(now.token == "fresh")
    #expect(inbox.wasReplaced(now))
    #expect(inbox.failure(of: now) == nil)
    #expect(inbox.addedCount == 0)
  }

  @Test func aVersionReplacedWhileReadingSaysSo() async throws {
    await start()
    #expect(await eventually { inbox.readArticles.count == 1 })
    var list = spy.waiting()
    list[0]["token"] = "same text, new token"
    spy.override("articles.new") { [list] _ in ok(["articles": list]) }
    await inbox.load()
    #expect(inbox.selected.map(inbox.wasReplaced) == false)
    #expect(inbox.readArticles.count == 1, "The same text stays read")
    list[0]["markdown"] = "new text"
    spy.override("articles.new") { [list] _ in ok(["articles": list]) }
    inbox.readingTime = .seconds(60)
    await inbox.load()
    #expect(inbox.selected.map(inbox.wasReplaced) == true)
    #expect(inbox.readArticles.isEmpty)
  }

  // MARK: Failures

  @Test func oneFailureDoesNotStopTheRest() async throws {
    await start()
    for _ in 0..<3 {
      let count = inbox.readArticles.count
      #expect(await eventually { inbox.readArticles.count > count || inbox.readArticles.count == 3 })
      inbox.step(1)
    }
    #expect(await eventually { inbox.readArticles.count == 3 })
    spy.override("articles.add") { _ in
      ok(["results": [["proposal_id": "prp_bayes", "added": true, "article_id": "a"],
                      ["proposal_id": "prp_total", "added": false, "error": "The disk is full."]]])
    }
    await inbox.addRead()?.value
    #expect(ids == ["prp_total", "prp_ind"], "An article without an answer comes back too")
    #expect(inbox.selectedID == "prp_total")
    #expect(inbox.selected.flatMap(inbox.failure) == "The disk is full.")
    #expect(inbox.addedCount == 1)
    spy.override("articles.add", nil)
    await inbox.addSelected()?.value
    #expect(ids == ["prp_ind"])
  }

  @Test func aFailedCallBringsTheArticleBack() async throws {
    await start()
    spy.override("articles.add") { _ in failed("internal", "The project is busy. Try again.") }
    await inbox.addSelected()?.value
    #expect(ids == ["prp_bayes", "prp_total", "prp_ind"])
    #expect(app.toast?.message == "Bayes' rule wasn't added.")
    inbox.select("prp_bayes")
    #expect(inbox.selected.flatMap(inbox.failure) == "The project is busy. Try again.")
  }

  @Test func articlesWithProblemsAreNeverSent() async throws {
    let (spy, app) = Self.make(.large)
    await app.open()
    await app.inbox.load()
    #expect(app.inbox.waiting.count == 40)
    app.inbox.setOnScreen(true)
    for id in ["prp_way", "prp_bad"] {
      app.inbox.select(id)
      try await Task.sleep(for: .milliseconds(60))
      #expect(app.inbox.addSelected() == nil)
    }
    #expect(app.inbox.readArticles.allSatisfy { $0.valid && !$0.fileInTheWay })
    #expect(spy.calls("articles.add").isEmpty)
  }

  // MARK: Order

  @Test func addingMovesToTheNextThenBackThenFinishes() async throws {
    await start()
    inbox.step(1)
    let first = inbox.addSelected()
    #expect(inbox.selectedID == "prp_ind", "Moves on without waiting for the engine")
    await first?.value
    #expect(inbox.selectedID == "prp_ind")
    await inbox.addSelected()?.value
    #expect(inbox.selectedID == "prp_bayes")
    await inbox.addSelected()?.value
    #expect(inbox.selected == nil)
    #expect(inbox.addedCount == 3)
    #expect(app.status?.newArticles.isEmpty == true)
  }

  @Test func anOldAnswerDoesNotBringAnAddedArticleBack() async throws {
    await start()
    let old = spy.waiting()
    await inbox.addSelected()?.value
    spy.override("articles.new") { _ in ok(["articles": old]) }
    await inbox.load()
    #expect(ids == ["prp_total", "prp_ind"])
  }

  // MARK: Discarding

  @Test func undoMeansTheEngineNeverHears() async throws {
    await start()
    inbox.discardSelected()
    #expect(inbox.selectedID == "prp_total")
    await inbox.load()
    #expect(ids == ["prp_total", "prp_ind"], "Stays hidden when the list loads again")
    #expect(app.toast?.message == "Discarded Bayes' rule")
    #expect(app.status?.newArticles.count == 3 && inbox.waitingCount == 2, "The sidebar leaves it out at once")
    app.toast?.action?.run()
    #expect(app.toast == nil)
    #expect(inbox.waitingCount == 3)
    #expect(ids == ["prp_bayes", "prp_total", "prp_ind"])
    #expect(inbox.selectedID == "prp_bayes")
    inbox.finishBeforeQuitting()
    #expect(spy.calls("articles.discard").isEmpty)
  }

  @Test func discardHappensOnceTheUndoTimeHasPassed() async throws {
    await start()
    inbox.undoTime = .milliseconds(80)
    inbox.discardSelected()
    #expect(spy.calls("articles.discard").isEmpty)
    inbox.setOnScreen(false)  // Looking at something else doesn't cancel it.
    app.selection = .note("nt_prob8")
    #expect(await eventually { app.status?.newArticles.count == 2 })
    #expect(spy.calls("articles.discard").map { $0.params["proposal_id"] as? String } == ["prp_bayes"])
    #expect(inbox.discarded.isEmpty)
  }

  @Test func quittingWaitsForDiscardsAndAdds() async throws {
    await start()
    spy.override("articles.add") { _ in Thread.sleep(forTimeInterval: 0.1); return nil }
    inbox.addSelected()
    inbox.discardSelected()
    NotificationCenter.default.post(name: NSApplication.willTerminateNotification, object: nil)
    // No suspension since: both had to be done by the time quitting went on.
    #expect(spy.waiting().map { $0["proposal_id"] as? String } == ["prp_ind"])
  }

  @Test func openingAnotherProjectDiscardsInTheOldOne() async throws {
    let old = SpyTransport(.normal), new = SpyTransport(.normal)
    var made = 0
    let app = AppModel(project: URL(fileURLWithPath: "/demo")) { made += 1; return made == 1 ? old : new }
    await app.open()
    await app.inbox.load()
    app.inbox.discardSelected()
    await app.switchProject(to: URL(fileURLWithPath: "/other"))
    await app.inbox.load()
    #expect(app.inbox.waiting.count == 3)
    #expect(await eventually { old.calls("articles.discard").count == 1 })
    #expect(new.calls("articles.discard").isEmpty)
  }

  @Test func aFailedDiscardBringsTheArticleBack() async throws {
    await start()
    spy.override("articles.discard") { _ in failed("internal", "The project is busy.") }
    inbox.discardSelected()
    await inbox.commitDiscards()?.value
    #expect(ids == ["prp_bayes", "prp_total", "prp_ind"])
    #expect(app.toast?.message == "Bayes' rule wasn't discarded. The project is busy.")
  }

  @Test func anEmptyProjectHasNothingSelected() async throws {
    let (_, app) = Self.make(.empty)
    await app.open()
    await app.inbox.load()
    #expect(app.inbox.loaded && app.inbox.selected == nil)
    #expect(app.inbox.addSelected() == nil)
    app.inbox.discardSelected()
    #expect(app.inbox.discarded.isEmpty)
  }
}

@MainActor @Suite struct CitationTests {
  @Test func citationsAreOrderedOnceAndWithoutDefinitions() {
    #expect(RichText.citations(in: "a[^pg_2] b[^pg_1][^pg_2]\n\n[^pg_1]: x\n[^pg_9]: y") == ["pg_2", "pg_1"])
  }

  @Test func steppingSwapsThePageAndStopsAtTheEnds() async throws {
    let engine = Engine(project: URL(fileURLWithPath: "/demo"), transport: DemoTransport(.normal, step: 0))
    let article = try #require(try await engine.newArticles().first)
    let citations = CitationReader()
    citations.follow(article.markdown ?? "", sources: article.sources, engine: engine)
    #expect(citations.order == ["pg_nt_prob8_3", "pg_nt_prob8_2", "pg_nt_prob8_1"])
    #expect(!citations.step(-1))
    #expect(citations.step(1) && citations.position == 0)
    citations.step(-1)
    #expect(citations.position == 0)
    citations.step(1); citations.step(1); citations.step(1)
    #expect(citations.position == 2)
    #expect(await eventually { citations.pages["pg_nt_prob8_1"]?.pageNumber == 1 })
    #expect(citations.sources["pg_nt_prob8_1"]?.quotes.isEmpty == false)
    citations.open("gone")
    #expect(await eventually { citations.failures["gone"] != nil })
    citations.close()
    #expect(citations.selectedID == nil)
  }
}

@MainActor @Suite struct ArticleReaderTests {
  private let spy = SpyTransport(.normal)
  private let app: AppModel
  init() {
    let spy = spy
    app = AppModel(project: URL(fileURLWithPath: "/demo")) { spy }
  }

  @Test func linksMatchTitlesWithoutRegardToCase() async {
    await app.open()
    app.openLink("conditional PROBABILITY")
    #expect(app.selection == .article("art_cond"))
    app.openLink("Bayes' rule")
    #expect(app.selection == .article("art_cond"), "Not in the vault yet, so nothing happens")
    #expect(app.article(titled: "Independence#Example")?.articleId == "art_ind")
  }

  @Test func missingFileClearsStaleTextAndOpensCurrentSnapshot() async throws {
    await app.open()
    let reader = ArticleReader(app: app, articleID: "art_cond")
    await reader.load()
    #expect(reader.article != nil)
    spy.override("articles.read") { _ in failed("not_found", "Missing file.") }
    await reader.load()
    #expect(reader.article == nil && reader.failure != nil)
    spy.override("articles.history") { _ in
      ok(["revisions": [["run_id": "current", "applied_at": "2026-12-20", "current": true, "restorable": true]]])
    }
    spy.override("articles.restore_preview") { _ in
      ok(["run_id": "current", "after": "Saved", "diff": "+Saved", "token": "repair"])
    }
    await reader.openHistory()
    let history = try #require(reader.history)
    #expect(history.canRestore && history.preview?.before == nil)
    // Even identical text may require recreating a missing source copy.
    spy.override("articles.restore_preview") { _ in
      ok(["run_id": "current", "before": "Saved", "after": "Saved", "diff": "", "token": "copies"])
    }
    await history.select("current")
    spy.override("articles.read", nil)
    await reader.restore()
    #expect(spy.calls("articles.restore").first?.params["token"] as? String == "copies")
    #expect(reader.article != nil && reader.failure == nil)
  }

  @Test func restoreUsesThePreviewedToken() async throws {
    await app.open()
    let reader = ArticleReader(app: app, articleID: "art_cond")
    await reader.load()
    await reader.openHistory()
    let history = try #require(reader.history)
    #expect(history.versions.first?.current == true)
    #expect(history.selectedID == "run_1" && history.canRestore)
    await history.step(-1)
    #expect(history.selected?.current == true && !history.canRestore)
    await history.step(1)
    await reader.restore()
    #expect(spy.calls("articles.restore").first?.params["token"] as? String == "demo")
    #expect(reader.history == nil)
  }

  @Test func aRefusedRestoreLoadsTheComparisonAgain() async throws {
    await app.open()
    spy.override("articles.restore") { _ in failed("changed", "It changed.") }
    let reader = ArticleReader(app: app, articleID: "art_cond")
    await reader.openHistory()
    await reader.restore()
    let history = try #require(reader.history)
    #expect(history.failure != nil && history.canRestore)
    #expect(spy.calls("articles.restore_preview").count == 2)
  }
}

@MainActor @Suite(.serialized) struct EngineSchedulingTests {
  /// A zero timeout samples the group without blocking the main actor.
  private var hasPendingWrites: Bool { Engine.pendingWrites.wait(timeout: .now()) == .timedOut }

  @Test(arguments: ["notes.save_page", "articles.restore", "notes.import", "vault.reindex"])
  func quitWaitsForWrites(_ method: String) async throws {
    let spy = SpyTransport(.empty)
    let engine = Engine(project: URL(fileURLWithPath: "/demo"), transport: spy)
    let gate = DispatchSemaphore(value: 0)
    spy.override(method) { _ in
      _ = gate.wait(timeout: .now() + 5)
      return ok([:])
    }
    let task = Task { () throws -> Nothing in try await engine.call(method) }
    #expect(await eventually { !spy.calls(method).isEmpty })
    #expect(hasPendingWrites)
    gate.signal()
    _ = try await task.value
    #expect(!hasPendingWrites)
  }

  @Test(arguments: ["project.settings", "project.health", "project.save_settings", "project.release_models"])
  func stalledProbeDoesNotBlockSaving(_ method: String) async throws {
    let spy = SpyTransport(.empty)
    let engine = Engine(project: URL(fileURLWithPath: "/demo"), transport: spy)
    let gate = DispatchSemaphore(value: 0)
    spy.override(method) { _ in
      _ = gate.wait(timeout: .now() + 5)
      return ok([:])
    }
    spy.override("notes.save_page") { _ in ok([:]) }
    let probe = Task { () throws -> Nothing in try await engine.call(method) }
    #expect(await eventually { !spy.calls(method).isEmpty })
    let save = Task { () throws -> Nothing in try await engine.call("notes.save_page") }
    #expect(await eventually { !spy.calls("notes.save_page").isEmpty })
    gate.signal()
    _ = try await probe.value
    _ = try await save.value
  }
}
