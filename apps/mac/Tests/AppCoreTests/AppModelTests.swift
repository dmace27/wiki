import Foundation
import Testing
@testable import AppCore

@MainActor @Suite struct AppModelTests {
  private func app(_ size: DemoTransport.Size = .normal, step: Double = 0, failingItem: Int? = nil) async -> AppModel {
    let model = AppModel(project: URL(fileURLWithPath: "/demo"), isDemo: true) { DemoTransport(size, step: step, failingItem: failingItem) }
    await model.open()
    return model
  }
  private func settle(_ app: AppModel, _ done: () -> Bool) async throws {
    for _ in 0..<400 where !done() { try await Task.sleep(for: .milliseconds(10)) }
    try #require(done(), "timed out; running: \(String(describing: app.jobs.running))")
  }

  @Test func opensWhereTheUserIsNeeded() async {
    #expect(await app().selection == .newArticles)
    #expect(await app(.empty).selection == nil)
  }

  @Test func readingHandwritingContinuesToTranscribing() async throws {
    let app = await app()
    app.start(.read(retryFailed: false), for: "nt_new")
    try await settle(app) { app.jobs.running == nil && app.note("nt_new")?.wasRead == true }
    let note = try #require(app.note("nt_new"))
    #expect(note.needsYou == 6)
    #expect(note.withoutSuggestion == 0)
  }

  @Test func importingStartsReading() async throws {
    let app = await app(.empty)
    await app.importFiles([URL(fileURLWithPath: "/x/Week 10.pdf")], handwritten: false)
    let note = try #require(app.status?.notes.first)
    #expect(app.selection == .note(note.noteId))
    try await settle(app) { app.note(note.noteId)?.wasRead == true && app.jobs.running == nil }
    #expect(app.note(note.noteId)?.needsYou == 0)
  }

  @Test func importingTypedPDFAsHandwritingReplacesTypedPages() async throws {
    let app = await app(.empty)
    let file = URL(fileURLWithPath: "/x/Week 10.pdf")
    await app.importFiles([file], handwritten: false)
    try await settle(app) { app.jobs.running == nil }
    let typed = try #require(app.status?.notes.first)
    #expect(typed.pages.ready == 6)
    await app.importFiles([file], handwritten: true)
    try await settle(app) { app.jobs.running == nil }
    #expect(app.status?.notes.count == 1)
    #expect(app.note(typed.noteId)?.needsYou == 6)
    #expect(app.note(typed.noteId)?.withoutSuggestion == 0)
  }

  @Test func theSameWorkIsNeverQueuedTwiceAndJobsRunOneAtATime() async throws {
    let app = await app(step: 0.05)
    app.start(.findConcepts, for: "nt_stats")
    app.start(.findConcepts, for: "nt_stats")
    app.start(.read(retryFailed: false), for: "nt_new")
    #expect(app.jobs.running?.noteID == "nt_stats")
    #expect(app.jobs.waiting.map(\.noteID) == ["nt_new"])
    app.jobs.stop("nt_new")
    #expect(app.jobs.waiting.isEmpty)
    try await settle(app) { app.jobs.running == nil }
    #expect(app.note("nt_stats")?.conceptsFound == true)
  }

  @Test func stoppingIsNotAFailureAndDoesNotContinue() async throws {
    let app = await app(step: 5)  // Far longer than a busy main thread can delay the stop.
    app.start(.read(retryFailed: false), for: "nt_new")
    try await Task.sleep(for: .milliseconds(120))
    app.jobs.stop("nt_new")
    try await settle(app) { app.jobs.running == nil }
    #expect(app.jobs.failures.isEmpty)
    #expect(app.note("nt_new")?.wasRead == false)
  }

  @Test func aFailureIsKeptForItsNote() async throws {
    let app = await app()
    app.jobs.start = { _ in .init { $0.finish(throwing: EngineError(code: "model_unavailable", message: "Ollama isn't running.")) } }
    app.start(.findConcepts, for: "nt_stats")
    try await settle(app) { app.jobs.running == nil }
    #expect(app.jobs.failures["nt_stats"] == "Ollama isn't running.")
  }

  @Test func partialTranscriptionNamesFailedPage() async throws {
    let app = await app(failingItem: 2)
    app.start(.read(retryFailed: false), for: "nt_new")
    try await settle(app) { app.jobs.running == nil }
    #expect(app.note("nt_new")?.withoutSuggestion == 1)
    #expect(app.jobs.failures["nt_new"] == "Page 2: Model request failed.")
  }

  @Test func partialArticleNotificationCountsOnlySavedResults() async throws {
    let app = await app(failingItem: 1)
    var summary = ""
    app.jobs.onFinish = { job, _ in summary = job.failureSummary }
    app.start(.write(titles: ["Variance", "Mean"], version: "demo"), for: "nt_stats")
    try await settle(app) { app.jobs.running == nil }
    #expect(summary == "Saved 1 article. Open the note to see what failed.")
  }

  @Test func failedArticleDoesNotReportSuccess() async throws {
    let app = await app(failingItem: 1)
    var succeeded: Bool?
    app.jobs.onFinish = { _, success in succeeded = success }
    app.start(.write(titles: ["Variance"], version: "demo"), for: "nt_stats")
    try await settle(app) { app.jobs.running == nil }
    #expect(succeeded == false)
    #expect(app.jobs.failures["nt_stats"] == "Variance: Model request failed.")
  }

  @Test func stopDuringCompletionPreventsTranscription() async throws {
    let app = await app()
    let finish = app.jobs.onFinish
    app.jobs.onFinish = { job, success in
      app.jobs.stop(job.noteID)
      await finish(job, success)
    }
    app.start(.read(retryFailed: false), for: "nt_new")
    try await settle(app) { app.jobs.running == nil }
    #expect(app.note("nt_new")?.withoutSuggestion == 6)
    app.jobs.onFinish = finish
  }

  @Test func arrowKeysWalkTheSidebarAndStopAtItsEnds() {
    let order: [Selection] = [.newArticles, .note("a"), .article("b")]
    #expect(Sidebar.neighbor(of: .newArticles, .down, in: order) == .note("a"))
    #expect(Sidebar.neighbor(of: .article("b"), .down, in: order) == nil)
    #expect(Sidebar.neighbor(of: nil, .down, in: order) == .newArticles)
    #expect(Sidebar.neighbor(of: .note("a"), .left, in: order) == nil)
  }

  @Test func pageRangesReadNaturally() {
    #expect(PageRange.text([3, 1, 2, 7]) == "1–3, 7")
    #expect(PageRange.text([4, 4]) == "4")
    #expect(PageRange.text([]) == "")
  }
}
