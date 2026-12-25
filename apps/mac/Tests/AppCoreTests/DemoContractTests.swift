import Foundation
import Testing
@testable import AppCore

/// The demo must decode as every type in ENGINE.md, or the interface workers
/// build against would drift from the contract.
@Suite struct DemoContractTests {
  let engine = Engine(project: URL(fileURLWithPath: "/demo"), transport: DemoTransport(.normal, step: 0))

  @Test func everyQuickCallDecodes() async throws {
    let status = try await engine.open(create: false)
    #expect(status.notes.count == 4)
    #expect(try await engine.pages(of: "nt_prob8").pages.count == 14)
    #expect(try await engine.sourcePage("pg_nt_prob8_3").pageNumber == 3)
    #expect(try await engine.newArticles().count == 3)
    #expect(try await engine.concepts(of: "nt_linalg").concepts.count == 5)
    #expect(try await engine.history(of: "art_cond").count == 2)
    #expect(try await engine.settings().ollamaRunning)
    #expect(try await !engine.search("independent").isEmpty)
    _ = try await engine.article("art_cond")
    _ = try await engine.health()
    _ = try await engine.checkVault()
  }

  @Test func savingAStalePageIsRefused() async throws {
    let page = try #require(try await engine.pages(of: "nt_prob8").pages.first { $0.state == .toCheck })
    let saved = try await engine.save(page, of: "nt_prob8", text: "fixed")
    #expect(saved.state == .checked)
    await #expect(throws: EngineError.self) { try await engine.save(page, of: "nt_prob8", text: "again") }
  }
}
