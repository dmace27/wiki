import AppKit
import Observation
import SwiftUI

/// What the main area shows.
public enum Selection: Hashable, Sendable {
  case note(String), newArticles, article(String)
}

public struct Toast: Equatable, Identifiable {
  public let id = UUID()
  public var message: String
  public var isError = false
  public var action: (title: String, run: @MainActor () -> Void)?
  public static func == (a: Toast, b: Toast) -> Bool { a.id == b.id }
}

/// State shared by every screen. Screens own what only they need.
@MainActor @Observable public final class AppModel {
  public private(set) var engine: Engine
  public private(set) var status: ProjectStatus?
  /// Set when the project can't be opened; the window shows it instead of content.
  public private(set) var openFailure: EngineError?
  public let jobs = JobCenter()
  public var selection: Selection?
  public var toast: Toast?
  /// Articles waiting for a yes. Kept here so reading progress and a discard
  /// that can still be undone outlive the screen.
  @ObservationIgnored private(set) lazy var inbox = ArticleInbox(app: self)
  /// Files from the Dock or Finder, waiting for the window to ask about them.
  var filesToAdd: [URL] = []
  /// Counters the menu bar bumps to reach views that own the behavior.
  var addRequest = 0
  var searchRequest = 0
  static let releaseKey = "releasesModels"
  /// Keeps the Mac awake while a job runs, and only then.
  @ObservationIgnored private var activity: NSObjectProtocol?
  @ObservationIgnored let isDemo: Bool
  @ObservationIgnored private let makeTransport: () -> Transport

  public init(project: URL, isDemo: Bool = false, transport: @escaping () -> Transport) {
    self.isDemo = isDemo
    makeTransport = transport
    engine = Engine(project: project, transport: transport())
    jobs.start = { [unowned self] job in
      switch job.kind {
      case .read(let retry): engine.read(job.noteID, retryFailed: retry)
      case .suggest: engine.suggest(job.noteID)
      case .findConcepts: engine.findConcepts(job.noteID)
      case .write(let titles, let version): engine.write(titles, from: job.noteID, version: version)
      }
    }
    jobs.prepare = { [unowned self] job in
      if case .read = job.kind { return }  // Reading uses macOS, not a model.
      if !self.isDemo { await Ollama.ensureRunning(engine) }
    }
    jobs.onItem = { [unowned self] _, _ in Task { await refresh() } }
    jobs.onFinish = { [unowned self] job, succeeded in await finished(job, succeeded: succeeded) }
    jobs.onIdle = { [unowned self] in becameIdle() }
  }

  // MARK: Project

  public func open(create: Bool = false) async {
    do {
      status = Self.sorted(try await engine.open(create: create))
      openFailure = nil
      if selection == nil { selection = firstThingToDo }
    } catch {
      status = nil
      openFailure = error as? EngineError ?? EngineError(code: "internal", message: error.localizedDescription)
    }
  }

  /// Create a project in this folder, or bring an existing one up to date.
  public func switchProject(to url: URL) async {
    await jobs.stopAll()
    engine = Engine(project: url, transport: makeTransport())
    selection = nil
    await open(create: true)
    if openFailure == nil, !isDemo { ProjectLocation.saved = url }
  }

  /// Open an existing project. A folder without one leads to the welcome
  /// screen, which asks before creating anything.
  public func openProject(_ url: URL) async {
    await jobs.stopAll()
    engine = Engine(project: url, transport: makeTransport())
    selection = nil
    await open()
    if openFailure == nil, !isDemo { ProjectLocation.saved = url }
  }

  /// Read the project again. Called when the app comes to the front and after
  /// work, never on a timer.
  public func refresh() async {
    do {
      let project = engine
      let fresh = Self.sorted(try await project.status())
      guard project === engine else { return }
      if fresh != status { status = fresh }
    } catch { show(error) }
  }

  /// Titles in Finder's order, so "Week 2" comes before "Week 10".
  private static func sorted(_ status: ProjectStatus) -> ProjectStatus {
    var status = status
    status.articles.sort { $0.title.localizedStandardCompare($1.title) == .orderedAscending }
    return status
  }

  /// Open where the user is needed: articles to read, then pages to check.
  var firstThingToDo: Selection? {
    guard let status else { return nil }
    if !status.newArticles.isEmpty { return .newArticles }
    let note = status.notes.first { $0.needsYou > 0 } ?? status.notes.first
    return note.map { .note($0.noteId) } ?? status.articles.first.map { .article($0.articleId) }
  }

  public func note(_ id: String) -> Note? { status?.notes.first { $0.noteId == id } }

  // MARK: Work

  /// Import files and start reading them right away.
  public func importFiles(_ files: [URL], handwritten: Bool) async {
    do {
      let project = engine
      let typed = Set(status?.notes.filter { !$0.handwritten }.map(\.noteId) ?? [])
      let results = try await project.importFiles(files, handwritten: handwritten)
      guard project === engine else { return }
      await refresh()
      guard project === engine else { return }
      let imported = results.files.compactMap(\.noteId)
      if let first = imported.first { selection = .note(first) }
      // Old typed pages still count as read until the replacement commits.
      for file in results.files where file.error == nil {
        guard let id = file.noteId, let note = note(id) else { continue }
        let converted = handwritten && note.handwritten && typed.contains(id)
        if !note.wasRead || converted { start(.read(retryFailed: false), for: id) }
      }
      if let failed = results.files.first(where: { $0.error != nil }) {
        let name = URL(fileURLWithPath: failed.path).lastPathComponent
        show(EngineError(code: "invalid_input", message: "Couldn't add \(name). \(failed.error ?? "")"))
      }
    } catch { show(error) }
  }

  public func start(_ kind: Job.Kind, for noteID: String) {
    if activity == nil {
      activity = ProcessInfo.processInfo.beginActivity(options: .idleSystemSleepDisabled, reason: "Working on notes")
    }
    if !isDemo { Notifier.prepare() }
    jobs.add(Job(kind: kind, noteID: noteID, noteName: note(noteID)?.name ?? ""))
  }

  private func finished(_ job: Job, succeeded: Bool) async {
    await refresh()
    guard !Task.isCancelled, let note = note(job.noteID) else { return }
    guard succeeded else {
      if !isDemo, NSApp?.isActive == false {
        Notifier.tell("Work on \(note.name) needs attention", "Open the note to see what failed and what was saved.")
      }
      return
    }
    // Reading handwriting leaves rough text. Go straight on to the better
    // transcription, so the user returns to pages that are ready to check.
    if case .read = job.kind, note.handwritten, note.withoutSuggestion > 0 {
      start(.suggest, for: note.noteId)
      return
    }
    guard !isDemo, NSApp?.isActive == false else { return }
    switch job.kind {
    case .read, .suggest:
      if note.needsYou > 0 { Notifier.tell("\(note.name) is ready to check", note.needsYou == 1 ? "1 page" : "\(note.needsYou) pages") }
    case .findConcepts: Notifier.tell("Concepts found in \(note.name)", "Choose which to write about")
    case .write: Notifier.tell("New articles are ready", "From \(note.name)")
    }
  }

  private func becameIdle() {
    if let activity { ProcessInfo.processInfo.endActivity(activity) }
    activity = nil
    if !isDemo, UserDefaults.standard.object(forKey: Self.releaseKey) as? Bool ?? true {
      Task { await engine.releaseModels() }
    }
  }

  // MARK: Messages

  public func show(_ error: Error) {
    if error is CancellationError { return }
    toast = Toast(message: error.localizedDescription, isError: true)
  }
  public func say(_ message: String) { toast = Toast(message: message) }

  public func openInObsidian(_ path: String) {
    var link = URLComponents(string: "obsidian://open")!
    link.queryItems = [URLQueryItem(name: "path", value: path)]
    if let url = link.url, NSWorkspace.shared.urlForApplication(toOpen: url) != nil {
      NSWorkspace.shared.open(url)
    } else {
      NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath: path)])
    }
  }
}
