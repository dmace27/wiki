import Foundation
import Testing
@testable import AppCore

/// Decodes what the real C++ engine sends as the app's own types. Runs only
/// with the engine built:
///
///   KC_SERVICE_LIB=.../libkc_service.dylib KC_WORKER=.../kc-worker swift test
///
/// Set KC_TEST_PROJECT to a disposable project to also decode everything in
/// it, such as suggestions and articles. That part changes nothing.
private let environment = ProcessInfo.processInfo.environment
private let hasEngine = environment["KC_SERVICE_LIB"] != nil && environment["KC_WORKER"] != nil

@Suite(.enabled(if: hasEngine), .serialized) struct LiveEngineTests {
  let transport = LiveTransport()

  /// Every event of a job; the last one must be `done`.
  private func finish(_ job: AsyncThrowingStream<JobEvent, Error>) async throws -> [JobEvent] {
    var events: [JobEvent] = []
    for try await event in job { events.append(event) }
    #expect(events.last?.event == .done)
    return events
  }

  @Test func aNewProjectDecodes() async throws {
    let folder = FileManager.default.temporaryDirectory.appendingPathComponent("kc-live-\(UUID().uuidString)")
    defer { try? FileManager.default.removeItem(at: folder) }
    try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
    let engine = Engine(project: folder.appendingPathComponent("project"), transport: transport)

    do {
      _ = try await engine.status()
      Issue.record("a missing project was opened")
    } catch let error as EngineError { #expect(error.code == "invalid_project") }
    #expect(try await engine.open(create: true).notes.isEmpty)
    #expect(try await engine.settings().writeModel.isEmpty == false)
    #expect(try await engine.health().checks.count >= 8)

    let file = folder.appendingPathComponent("Limits.md")
    try "# Limits\n\nA limit is a value.\n".write(to: file, atomically: true, encoding: .utf8)
    let files = try await engine.importFiles([file, folder.appendingPathComponent("gone.pdf")], handwritten: false).files
    #expect(files.count == 2 && files[0].error == nil && files[1].noteId == nil && files[1].error != nil)
    let note = try #require(files[0].noteId)
    #expect(try await engine.pages(of: note).pages.isEmpty)
    _ = try await finish(engine.read(note))

    let page = try #require(try await engine.pages(of: note).pages.first)
    #expect(page.state == .ready && page.imagePath == nil && page.suggestion == nil)
    #expect(try await engine.save(page, of: note, text: "Fixed").state == .checked)
    do {
      _ = try await engine.save(page, of: note, text: "Again")
      Issue.record("a stale page was saved")
    } catch let error as EngineError { #expect(error.code == "changed") }
    #expect(try await engine.concepts(of: note).found == false)
    #expect(try await engine.newArticles().isEmpty)
    #expect(try await engine.search("limit").isEmpty)
    #expect(try await engine.checkVault().issues.isEmpty)
    try await engine.reindexVault()
  }

  @Test(.enabled(if: environment["KC_TEST_PROJECT"] != nil)) func aFullProjectDecodes() async throws {
    let engine = Engine(project: URL(fileURLWithPath: environment["KC_TEST_PROJECT"]!), transport: transport)
    let status = try await engine.open(create: false)
    var suggestions = 0, revisions = 0
    for note in status.notes {
      let pages = try await engine.pages(of: note.noteId).pages
      #expect(pages.count == note.pages.total)
      #expect(pages.filter(\.needsYou).count == note.needsYou)
      suggestions += pages.filter { $0.suggestion != nil }.count
      _ = try await engine.concepts(of: note.noteId)
    }
    let new = try await engine.newArticles()
    #expect(new.map(\.proposalId) == status.newArticles.map(\.proposalId))
    for source in new.flatMap(\.sources) { #expect(try await engine.sourcePage(source.pageId).pageId == source.pageId) }
    for article in status.articles {
      #expect(try await engine.article(article.articleId).title == article.title)
      for revision in try await engine.history(of: article.articleId) where revision.restorable {
        #expect(try await engine.restorePreview(revision.runId).runId == revision.runId)
        revisions += 1
      }
    }
    _ = try await engine.checkVault()
    print("decoded \(suggestions) suggestions, \(new.count) new articles, \(status.articles.count) articles, \(revisions) versions")
  }
}
