import Foundation
import Observation

/// One article from the vault, and its earlier versions while they are open.
@MainActor @Observable final class ArticleReader {
  private(set) var article: Article?
  private(set) var failure: String?
  private(set) var history: VersionHistory?
  @ObservationIgnored private let app: AppModel
  @ObservationIgnored let articleID: String

  init(app: AppModel, articleID: String) {
    self.app = app
    self.articleID = articleID
  }

  @ObservationIgnored private var request = 0

  func load() async {
    request += 1
    let current = request
    do {
      let fresh = try await app.engine.article(articleID)
      guard current == request else { return }
      if fresh != article { article = fresh }
      failure = nil
    } catch {
      guard current == request else { return }
      article = nil
      failure = error.localizedDescription
    }
  }

  func openHistory() async {
    let history = VersionHistory(engine: app.engine, articleID: articleID)
    self.history = history
    await history.load(preferCurrent: failure != nil)
  }

  func closeHistory() { history = nil }

  func restore() async {
    guard let history, let date = history.selected?.date, await history.restore() else { return }
    self.history = nil
    app.say("Restored the version from \(date).")
    await load()
    await app.refresh()
  }
}

/// Dated versions of an article, newest first, and what going back would change.
@MainActor @Observable final class VersionHistory {
  private(set) var versions: [ArticleHistory.Revision] = []
  private(set) var loaded = false
  private(set) var selectedID: String?
  /// The selected version compared with the article as it is now.
  private(set) var preview: RestorePreview?
  private(set) var failure: String?
  private(set) var restoring = false
  @ObservationIgnored private let engine: Engine
  @ObservationIgnored private let articleID: String

  init(engine: Engine, articleID: String) {
    self.engine = engine
    self.articleID = articleID
  }

  var selected: ArticleHistory.Revision? { versions.first { $0.runId == selectedID } }
  var canRestore: Bool { preview != nil && !restoring }

  func load(preferCurrent: Bool = false) async {
    do {
      versions = try await engine.history(of: articleID).sorted { $0.appliedAt > $1.appliedAt }
      loaded = true
      // Start with the latest saved copy when the file needs repair.
      if let version = versions.first(where: { $0.current == preferCurrent && $0.restorable })
        ?? versions.first(where: { $0.restorable }) ?? versions.first {
        await select(version.runId)
      } else {
        failure = "No saved versions are available."
      }
    } catch {
      loaded = true
      failure = error.localizedDescription
    }
  }

  func select(_ id: String) async {
    guard let version = versions.first(where: { $0.runId == id }) else { return }
    selectedID = id
    preview = nil
    failure = nil
    guard version.restorable else {
      failure = "This version wasn't kept, so it can't be shown or restored."
      return
    }
    do {
      let preview = try await engine.restorePreview(id)
      if selectedID == id { self.preview = preview }
    } catch { if selectedID == id { failure = error.localizedDescription } }
  }

  func step(_ offset: Int) async {
    guard let index = versions.firstIndex(where: { $0.runId == selectedID }), versions.indices.contains(index + offset) else { return }
    await select(versions[index + offset].runId)
  }

  /// Go back to the version shown. False if it didn't happen.
  func restore() async -> Bool {
    guard let preview, !restoring else { return false }
    restoring = true
    defer { restoring = false }
    do {
      try await engine.restore(preview)
      return true
    } catch let error as EngineError where error.code == "changed" {
      await select(preview.runId)
      if failure == nil { failure = "The article changed since you opened this. The comparison is up to date now." }
    } catch { failure = error.localizedDescription }
    return false
  }
}

extension ArticleHistory.Revision {
  /// "Dec 20, 2026 at 6:04 PM", in the user's own format.
  var date: String { Self.format(appliedAt) }

  static func format(_ timestamp: String) -> String {
    let parsed = (try? Date(timestamp, strategy: .iso8601))
      ?? (try? Date(timestamp, strategy: Date.ISO8601FormatStyle(includingFractionalSeconds: true)))
    return parsed?.formatted(date: .abbreviated, time: .shortened) ?? timestamp
  }
}
