import AppKit
import Foundation
import Testing

@testable import AppCore

/// The whole path from a handwritten PDF to an article in the vault, through
/// the app's own state and job code, the real engine, and the real local
/// models. It takes minutes, so it only runs when asked:
///
///     KC_LIVE_TEST=/an/empty/folder KC_SERVICE_LIB=... KC_WORKER=... \
///       ./test.sh --filter LiveWorkflowTests
///
/// The folder is left behind so its vault can be looked at.
@MainActor struct LiveWorkflowTests {
  nonisolated static let folder = ProcessInfo.processInfo.environment["KC_LIVE_TEST"]

  @Test(.enabled(if: folder != nil)) func handwritingBecomesAnArticle() async throws {
    let root = URL(fileURLWithPath: Self.folder!)
    let app = AppModel(project: root.appendingPathComponent("project"), transport: { LiveTransport() })
    await app.open(create: true)
    #expect(app.openFailure == nil)

    let health = try await app.engine.health()
    for check in health.checks { print("health:", check.name, check.outcome, check.detail) }

    // Import starts reading, and reading handwriting goes on to transcribing.
    let pdf = root.appendingPathComponent("Probability notes.pdf")
    try writePDF(to: pdf)
    await app.importFiles([pdf], handwritten: true)
    try await waitUntilIdle(app, "read and transcribe")
    let note = try #require(app.status?.notes.first)
    #expect(note.name == "Probability notes")
    #expect(note.pages.toCheck == 2)
    #expect(note.withoutSuggestion == 0)

    let pages = try await app.engine.pages(of: note.noteId).pages
    for page in pages where page.needsYou {
      let suggestion = try #require(page.suggestion)
      print("page \(page.pageNumber):", suggestion.text, "flags:", suggestion.flags.map(\.reasons))
      #expect(page.imagePath.map(FileManager.default.fileExists) == true)
      let saved = try await app.engine.save(page, of: note.noteId, text: suggestion.text)
      #expect(saved.state == .checked)
    }
    await app.refresh()
    #expect(app.note(note.noteId)?.needsYou == 0)

    app.start(.findConcepts, for: note.noteId)
    try await waitUntilIdle(app, "find concepts")
    let list = try await app.engine.concepts(of: note.noteId)
    print("concepts:", list.concepts.map(\.title))
    let concept = try #require(list.concepts.first)

    app.start(.write(titles: [concept.title], version: try #require(list.versionId)), for: note.noteId)
    try await waitUntilIdle(app, "write")
    let article = try #require(try await app.engine.newArticles().first)
    #expect(article.valid, "\(article.problems)")
    #expect(!article.sources.isEmpty)
    print(article.markdown ?? "no text")

    let added = try await app.engine.add([article])
    #expect(added.first?.added == true)
    await app.refresh()
    let written = try #require(app.status?.articles.first)
    #expect(FileManager.default.fileExists(atPath: written.path))
    #expect(app.status?.newArticles.isEmpty == true)
    #expect(try await app.engine.article(written.articleId).markdown == article.markdown)
    #expect(try await app.engine.history(of: written.articleId).count == 1)
    #expect(try await app.engine.search(String(concept.title.prefix(5))).isEmpty == false)
    #expect(try await app.engine.checkVault().issues.isEmpty)
  }

  /// Wait for all jobs, including follow-ups, and fail on the first problem.
  private func waitUntilIdle(_ app: AppModel, _ step: String) async throws {
    let start = ContinuousClock.now
    while app.jobs.running != nil || !app.jobs.waiting.isEmpty { try await Task.sleep(for: .milliseconds(200)) }
    print("\(step):", ContinuousClock.now - start)
    #expect(app.jobs.failures.isEmpty, "\(app.jobs.failures)")
  }

  /// Two invented pages in a handwriting font, drawn as pictures so the PDF
  /// has no text layer, like a real scan.
  private func writePDF(to url: URL) throws {
    let pages = [
      ["Conditional probability", "P(A|B) is the chance of A once we know B happened.",
       "P(A|B) = P(A ∩ B) / P(B), as long as P(B) > 0", "Example: draw 2 cards without replacement.",
       "P(2nd ace | 1st ace) = 3/51"],
      ["Bayes' rule", "It turns P(B|A) into P(A|B).", "P(A|B) = P(B|A) P(A) / P(B)",
       "Use it when a test result is known", "and we want the chance of the cause."],
    ]
    var box = CGRect(x: 0, y: 0, width: 612, height: 792)
    let context = try #require(CGContext(url as CFURL, mediaBox: &box, nil))
    let font = try #require(NSFont(name: "BradleyHandITCTT-Bold", size: 21))
    for lines in pages {
      let image = NSImage(size: NSSize(width: 1224, height: 1584))
      image.lockFocus()
      NSColor.white.setFill()
      NSRect(origin: .zero, size: image.size).fill()
      for (index, line) in lines.enumerated() {
        (line as NSString).draw(
          at: NSPoint(x: 110, y: 1380 - index * 110),
          withAttributes: [.font: NSFontManager.shared.convert(font, toSize: 40), .foregroundColor: NSColor.black])
      }
      image.unlockFocus()
      context.beginPDFPage(nil)
      context.draw(try #require(image.cgImage(forProposedRect: nil, context: nil, hints: nil)), in: box)
      context.endPDFPage()
    }
    context.closePDF()
  }
}
