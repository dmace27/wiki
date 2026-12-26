import Foundation

/// How requests reach the C++ code. The app uses `LiveTransport`; `--demo` and
/// tests use `DemoTransport`, which needs no engine, model, or real notes.
public protocol Transport: Sendable {
  /// Answer one quick call. Always called off the main thread.
  func call(_ request: Data) throws -> Data
  /// Run a long job. Cancelling the consuming task stops the job.
  func run(_ method: String, _ request: Data) -> AsyncThrowingStream<Data, Error>
}

public enum Param: Encodable, Sendable {
  case string(String), int(Int), bool(Bool), strings([String]), objects([[String: String]])
  public func encode(to encoder: Encoder) throws {
    var container = encoder.singleValueContainer()
    switch self {
    case .string(let value): try container.encode(value)
    case .int(let value): try container.encode(value)
    case .bool(let value): try container.encode(value)
    case .strings(let value): try container.encode(value)
    case .objects(let value): try container.encode(value)
    }
  }
}

/// Typed access to every method in ENGINE.md.
public final class Engine: Sendable {
  /// App-wide so switching projects cannot orphan an in-flight write.
  /// Only the quit path waits, and it does so asynchronously.
  static let pendingWrites = DispatchGroup()
  /// Register a button action before yielding to the main actor. Otherwise
  /// Quit can arrive before the task reaches its first engine call.
  @MainActor @discardableResult
  static func startWrite(_ action: @escaping @MainActor () async -> Void) -> Task<Void, Never> {
    pendingWrites.enter()
    return Task {
      defer { pendingWrites.leave() }
      await action()
    }
  }

  private static let mutations: Set<String> = [
    "project.open", "project.save_settings", "notes.import", "notes.save_page",
    "articles.add", "articles.discard", "articles.restore", "vault.reindex",
  ]
  private static let networkMethods: Set<String> = [
    "project.settings", "project.health", "project.save_settings", "project.release_models",
  ]

  public let project: URL
  private let transport: Transport
  /// Ollama probes can block on network timeouts. Keep them off the queue
  /// that serializes interactive requests such as page saves.
  private let probes = DispatchQueue(label: "kc.engine.ollama", qos: .utility)
  private let queue = DispatchQueue(label: "kc.engine", qos: .userInitiated)

  public init(project: URL, transport: Transport) {
    self.project = project
    self.transport = transport
  }

  private struct Request: Encodable {
    var method: String
    var project: String
    var params: [String: Param]
  }
  private struct Response<T: Decodable>: Decodable {
    var ok: Bool
    var result: T?
    var error: EngineError?
  }

  static let decoder: JSONDecoder = {
    let decoder = JSONDecoder()
    decoder.keyDecodingStrategy = .convertFromSnakeCase
    return decoder
  }()

  private func encode(_ method: String, _ params: [String: Param]) throws -> Data {
    try JSONEncoder().encode(Request(method: method, project: project.path, params: params))
  }

  func call<T: Decodable & Sendable>(_ method: String, _ params: [String: Param] = [:]) async throws -> T {
    let writes = Self.mutations.contains(method)
    if writes { Self.pendingWrites.enter() }
    defer { if writes { Self.pendingWrites.leave() } }
    let request = try encode(method, params)
    return try await withCheckedThrowingContinuation { continuation in
      let destination = Self.networkMethods.contains(method) ? probes : queue
      destination.async { [transport] in
        continuation.resume(with: Result {
          let response = try Self.decoder.decode(Response<T>.self, from: transport.call(request))
          if let result = response.result, response.ok { return result }
          throw response.error ?? EngineError(code: "internal", message: "The engine gave no answer.")
        })
      }
    }
  }

  func job(_ method: String, _ params: [String: Param]) -> AsyncThrowingStream<JobEvent, Error> {
    AsyncThrowingStream { continuation in
      let task = Task.detached { [self] in
        do {
          for try await line in transport.run(method, try encode(method, params)) {
            continuation.yield(try Self.decoder.decode(JobEvent.self, from: line))
          }
          continuation.finish()
        } catch { continuation.finish(throwing: error) }
      }
      continuation.onTermination = { _ in task.cancel() }
    }
  }

  // MARK: Project

  public func open(create: Bool) async throws -> ProjectStatus {
    struct Opened: Decodable, Sendable { var status: ProjectStatus }
    let opened: Opened = try await call("project.open", ["create": .bool(create)])
    return opened.status
  }
  public func status() async throws -> ProjectStatus { try await call("project.status") }
  public func health() async throws -> Health { try await call("project.health") }
  public func settings() async throws -> EngineSettings { try await call("project.settings") }
  public func saveSettings(writeModel: String, pageModel: String) async throws -> EngineSettings {
    try await call("project.save_settings",
                   ["write_model": .string(writeModel), "page_model": .string(pageModel)])
  }

  /// Free the memory the local models hold. Best effort.
  public func releaseModels() async { let _: Nothing? = try? await call("project.release_models") }

  // MARK: Notes

  public func importFiles(_ files: [URL], handwritten: Bool) async throws -> ImportResults {
    try await call("notes.import",
                   ["paths": .strings(files.map(\.path)), "handwritten": .bool(handwritten)])
  }
  public func pages(of noteID: String) async throws -> NotePages {
    try await call("notes.pages", ["note_id": .string(noteID)])
  }
  /// Save the text of a page and mark it checked. Fails with `changed` if the
  /// page is no longer the one the user was looking at.
  public func save(_ page: Page, of noteID: String, text: String) async throws -> Page {
    let saved: SavedPage = try await call("notes.save_page", [
      "note_id": .string(noteID), "page_number": .int(page.pageNumber),
      "page_id": .string(page.pageId), "expected_text_sha256": .string(page.textSha256),
      "text": .string(text),
    ])
    return saved.page
  }
  public func concepts(of noteID: String) async throws -> ConceptList {
    try await call("notes.concepts", ["note_id": .string(noteID)])
  }
  public func sourcePage(_ pageID: String) async throws -> SourcePage {
    try await call("page.show", ["page_id": .string(pageID)])
  }

  // MARK: Articles

  public func newArticles() async throws -> [NewArticle] {
    let list: NewArticles = try await call("articles.new")
    return list.articles
  }
  /// Add articles to the vault, each exactly as shown.
  public func add(_ articles: [NewArticle]) async throws -> [AddResults.Item] {
    let added: AddResults = try await call("articles.add", [
      "items": .objects(articles.compactMap { article in
        article.token.map { ["proposal_id": article.proposalId, "token": $0] }
      })
    ])
    return added.results
  }
  public func discard(_ proposalID: String) async throws {
    let _: Nothing = try await call("articles.discard", ["proposal_id": .string(proposalID)])
  }
  public func article(_ articleID: String) async throws -> Article {
    try await call("articles.read", ["article_id": .string(articleID)])
  }
  public func search(_ query: String) async throws -> [SearchResults.Hit] {
    let found: SearchResults = try await call("articles.search", ["query": .string(query)])
    return found.results
  }
  public func history(of articleID: String) async throws -> [ArticleHistory.Revision] {
    let history: ArticleHistory = try await call("articles.history", ["article_id": .string(articleID)])
    return history.revisions
  }
  public func restorePreview(_ runID: String) async throws -> RestorePreview {
    try await call("articles.restore_preview", ["run_id": .string(runID)])
  }
  public func restore(_ preview: RestorePreview) async throws {
    let _: Nothing = try await call(
      "articles.restore", ["run_id": .string(preview.runId), "token": .string(preview.token)])
  }
  public func checkVault() async throws -> VaultCheck { try await call("vault.check") }
  public func reindexVault() async throws { let _: Nothing = try await call("vault.reindex") }

  // MARK: Jobs

  public func read(_ noteID: String, retryFailed: Bool = false) -> AsyncThrowingStream<JobEvent, Error> {
    job("notes.read", ["note_id": .string(noteID), "retry_failed": .bool(retryFailed)])
  }
  public func suggest(_ noteID: String) -> AsyncThrowingStream<JobEvent, Error> {
    job("notes.suggest", ["note_id": .string(noteID)])
  }
  public func findConcepts(_ noteID: String) -> AsyncThrowingStream<JobEvent, Error> {
    job("notes.find_concepts", ["note_id": .string(noteID)])
  }
  public func write(_ titles: [String], from noteID: String, version: String) -> AsyncThrowingStream<JobEvent, Error> {
    job("notes.write", ["note_id": .string(noteID), "version_id": .string(version),
                        "titles": .strings(titles)])
  }
}
