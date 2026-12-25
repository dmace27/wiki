import Foundation
import Observation

/// Which source page is open beside an article, and what is known about it.
@MainActor @Observable final class CitationReader {
  /// The pages an article cites, in reading order, each once.
  private(set) var order: [String] = []
  private(set) var selectedID: String?
  private(set) var pages: [String: SourcePage] = [:]
  private(set) var failures: [String: String] = [:]
  /// What an unread article says it took from each page.
  private(set) var sources: [String: NewArticle.Source] = [:]
  @ObservationIgnored private var engine: Engine?
  @ObservationIgnored private var markdown: String?
  @ObservationIgnored private var preparing: Task<Void, Never>?

  var position: Int? { selectedID.flatMap(order.firstIndex) }

  /// Follow a different article. Its pages are looked up ahead of time, so the
  /// panel is complete the moment a citation is clicked.
  func follow(_ markdown: String, sources: [NewArticle.Source] = [], engine: Engine) {
    self.sources = Dictionary(sources.map { ($0.pageId, $0) }, uniquingKeysWith: { first, _ in first })
    guard markdown != self.markdown || engine !== self.engine else { return }
    if engine !== self.engine { pages = [:] }
    self.markdown = markdown
    self.engine = engine
    order = Self.citations(in: markdown)
    failures = [:]
    selectedID = nil
    preparing?.cancel()
    preparing = Task { [order] in
      // Holding an arrow key passes many articles; only prepare where it stops.
      try? await Task.sleep(for: .milliseconds(150))
      for id in order where !Task.isCancelled { await look(up: id) }
    }
  }

  func open(_ id: String) {
    selectedID = id
    Task { await look(up: id) }
  }

  func close() { selectedID = nil }

  /// Go to the next or previous citation. With the panel closed, going forward
  /// opens the first one, so citations can be reached without the mouse.
  @discardableResult func step(_ offset: Int) -> Bool {
    guard let position else {
      guard selectedID == nil, offset > 0, let first = order.first else { return false }
      open(first)
      return true
    }
    if order.indices.contains(position + offset) { open(order[position + offset]) }
    return true
  }

  private func look(up id: String) async {
    guard pages[id] == nil, let engine else { return }
    do {
      let page = try await engine.sourcePage(id)
      guard engine === self.engine else { return }
      pages[id] = page
      failures[id] = nil
    } catch {
      if engine === self.engine { failures[id] = error.localizedDescription }
    }
  }

  /// Page IDs cited in the text. `[^id]:` lines at the end only define them.
  static func citations(in markdown: String) -> [String] {
    var seen = Set<String>()
    return markdown.matches(of: #/\[\^([^\]\s]+)\](?!:)/#).map { String($0.output.1) }.filter { seen.insert($0).inserted }
  }
}
