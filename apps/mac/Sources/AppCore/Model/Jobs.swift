import Foundation
import Observation

/// Long work the user can start. Jobs run one at a time, because each may use
/// most of the machine through the local model.
public struct Job: Identifiable, Equatable, Sendable {
  public enum Kind: Equatable, Sendable {
    case read(retryFailed: Bool), suggest, findConcepts, write(titles: [String], version: String)
  }
  public let id = UUID()
  public let kind: Kind
  public let noteID: String
  public let noteName: String
  /// Progress includes skips and failures. Count actual output separately.
  var savedItems = 0
  var failureSummary: String {
    guard savedItems > 0 else { return "Open the note to see what failed." }
    let unit: String
    switch kind {
    case .write: unit = savedItems == 1 ? "article" : "articles"
    default: unit = savedItems == 1 ? "transcription" : "transcriptions"
    }
    return "Saved \(savedItems) \(unit). Open the note to see what failed."
  }
  public var done = 0
  public var total: Int?
  public var fraction: Double? { total.flatMap { $0 > 0 ? Double(done) / Double($0) : nil } }

  var stopMessage: String {
    if case .read(retryFailed: false) = kind {
      return "Stopping before reading finishes discards this reading. You can start again later."
    }
    return "Saved work is kept. You can start again later."
  }

  /// What is happening, in the user's words: "Reading page 4 of 58".
  public var headline: String {
    let step = total.map { min(done + 1, $0) }
    let progress = zip(step, total).map { " \($0) of \($1)" } ?? "s"
    switch kind {
    case .read: return "Reading page\(progress)"
    case .suggest: return "Transcribing page\(progress)"
    case .findConcepts: return "Finding concepts"
    case .write(let titles, _): return titles.count == 1 ? "Writing \(titles[0])" : "Writing article\(progress)"
    }
  }
}

private func zip<A, B>(_ a: A?, _ b: B?) -> (A, B)? { if let a, let b { (a, b) } else { nil } }

@MainActor @Observable public final class JobCenter {
  public private(set) var running: Job?
  public private(set) var waiting: [Job] = []
  /// Last failure per note, shown until that note's work runs again.
  public private(set) var failures: [String: String] = [:]

  @ObservationIgnored private var task: Task<Void, Never>?
  @ObservationIgnored var start: (Job) -> AsyncThrowingStream<JobEvent, Error> = { _ in .init { $0.finish() } }
  /// Gets the Mac ready for a job, such as opening Ollama.
  @ObservationIgnored var prepare: (Job) async -> Void = { _ in }
  /// Something was saved; the app should look again.
  @ObservationIgnored var onItem: (Job, JobEvent) -> Void = { _, _ in }
  @ObservationIgnored var onFinish: (Job, _ succeeded: Bool) async -> Void = { _, _ in }
  @ObservationIgnored var onIdle: () -> Void = {}

  public func isBusy(_ noteID: String) -> Bool { job(for: noteID) != nil }
  public func job(for noteID: String) -> Job? {
    running?.noteID == noteID ? running : waiting.first { $0.noteID == noteID }
  }

  public func add(_ job: Job) {
    // Pressing a button twice must not queue the same work twice.
    if running?.noteID == job.noteID && running?.kind == job.kind { return }
    if waiting.contains(where: { $0.noteID == job.noteID && $0.kind == job.kind }) { return }
    failures[job.noteID] = nil
    waiting.append(job)
    runNext()
  }

  /// Stop this note's running and waiting work.
  public func stop(_ noteID: String) {
    waiting.removeAll { $0.noteID == noteID }
    if running?.noteID == noteID { task?.cancel() }
  }

  /// Stop everything, as when another project opens: note IDs only mean
  /// something in the project the work was started in.
  func stopAll() async {
    waiting = []
    failures = [:]
    task?.cancel()
    await task?.value
  }

  public func dismissFailure(_ noteID: String) { failures[noteID] = nil }

  private func runNext() {
    guard running == nil else { return }
    guard !waiting.isEmpty else { return onIdle() }
    let job = waiting.removeFirst()
    running = job
    task = Task {
      var problem: String?
      var failedItems: [String] = []
      await prepare(job)
      if !Task.isCancelled {
        do {
          for try await event in start(job) {
            switch event.event {
            case .progress:
              running?.done = event.done ?? running?.done ?? 0
              running?.total = event.total
            case .item:
              if event.outcome == "failed" {
                let name = event.title ?? event.pageNumber.map { "Page \($0)" } ?? "Item"
                failedItems.append("\(name): \(event.error?.message ?? "Failed")")
              } else {
                if event.outcome == "proposed" || event.outcome == "suggested" {
                  running?.savedItems += 1
                }
                onItem(job, event)
              }
            case .error: problem = event.error?.message ?? "The job failed."
            case .done: break
            }
          }
        } catch { problem = error.localizedDescription }
      }
      // A successful stream can still contain failed pages or articles.
      if !failedItems.isEmpty {
        if let problem { failedItems.append(problem) }
        problem = failedItems.joined(separator: "\n")
      }
      let cancelled = Task.isCancelled
      if let problem, !cancelled { failures[job.noteID] = problem }
      await onFinish(running ?? job, problem == nil && !cancelled)
      running = nil
      runNext()
    }
  }
}
