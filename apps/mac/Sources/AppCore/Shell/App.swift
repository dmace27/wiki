import AppKit
import SwiftUI

/// Launch options, for development and screenshots:
///   --demo [empty|normal|large]   invented project, nothing is saved
///   --project PATH                open this project
///   --state STEP,STEP             demo only: steps to take on that screen first
///   --screen new|note:ID|article:ID, or settings|welcome|add|gallery[:lines|article|diff|...] for a snapshot
///   --appearance light|dark       --size WxH
///   --snapshot FILE.png           draw the window to a file and quit
///   --wait SECONDS                time to settle before the snapshot
struct LaunchOptions {
  static let current = LaunchOptions(CommandLine.arguments)
  var demo: DemoTransport.Size?
  var project: URL?
  var screen: Selection?
  var state: [String] = []
  /// A view that normally opens on its own, drawn alone in a snapshot.
  var panel: String?
  /// The page of `RichTextGallery` that `--screen gallery:PAGE` shows.
  var galleryPage = "lines"
  var appearance: NSAppearance?
  var size: CGSize?
  var snapshot: URL?
  var wait = 1.0

  init(_ arguments: [String]) {
    func value(_ name: String) -> String? {
      guard let index = arguments.firstIndex(of: name), index + 1 < arguments.count, !arguments[index + 1].hasPrefix("--") else { return nil }
      return arguments[index + 1]
    }
    if arguments.contains("--demo") { demo = value("--demo").flatMap(DemoTransport.Size.init) ?? .normal }
    project = value("--project").map { URL(fileURLWithPath: $0) }
    if let screen = value("--screen") {
      let parts = screen.split(separator: ":", maxSplits: 1).map(String.init)
      switch parts[0] {
      case "note" where parts.count == 2: self.screen = .note(parts[1])
      case "article" where parts.count == 2: self.screen = .article(parts[1])
      case "gallery":
        panel = parts[0]
        if parts.count == 2 { galleryPage = parts[1] }
      case "settings", "welcome", "add": panel = parts[0]
      default: self.screen = .newArticles
      }
    }
    state = value("--state")?.split(separator: ",").map(String.init) ?? []
    appearance = value("--appearance").flatMap { NSAppearance(named: $0 == "dark" ? .darkAqua : .aqua) }
    if let parts = value("--size")?.split(separator: "x").compactMap({ Double($0) }), parts.count == 2 {
      size = CGSize(width: parts[0], height: parts[1])
    }
    snapshot = value("--snapshot").map { URL(fileURLWithPath: $0) }
    wait = value("--wait").flatMap(Double.init) ?? 1
  }
}

public struct KnowledgeCompilerApp: App {
  @NSApplicationDelegateAdaptor(AppDelegate.self) private var delegate
  public init() {}
  public var body: some Scene {
    Window("Knowledge Compiler", id: "main") {
      MainWindow(app: delegate.app).frame(minWidth: 900, minHeight: 600)
    }
    .windowStyle(.hiddenTitleBar)
    .defaultSize(width: 1180, height: 760)
    .commands { AppCommands(app: delegate.app) }

    Settings { SettingsView(app: delegate.app) }
  }
}

@MainActor final class AppDelegate: NSObject, NSApplicationDelegate {
  let app: AppModel

  override init() {
    let options = LaunchOptions.current
    if let demo = options.demo {
      app = AppModel(project: URL(fileURLWithPath: "/demo"), isDemo: true) { DemoTransport(demo) }
    } else {
      let live = LiveTransport()
      app = AppModel(project: options.project ?? ProjectLocation.saved) { live }
    }
    super.init()
  }

  func applicationDidFinishLaunching(_ notification: Notification) {
    let options = LaunchOptions.current
    NSApp.setActivationPolicy(options.snapshot == nil ? .regular : .accessory)
    if let appearance = options.appearance { NSApp.appearance = appearance } else { Appearance.saved.apply() }
    app.selection = options.screen
    Task {
      await app.open()
      if let file = options.snapshot { await Snapshot.take(file, app: app, size: options.size, wait: options.wait) }
    }
    if options.snapshot == nil { NSApp.activate() }
  }

  func applicationDidBecomeActive(_ notification: Notification) {
    if app.status != nil { Task { await app.refresh() } }
  }

  func application(_ application: NSApplication, open urls: [URL]) { app.filesToAdd = urls }

  func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
    guard let job = app.jobs.running, !app.isDemo else { return app.inbox.prepareToQuit() }
    let alert = NSAlert()
    alert.messageText = "Stop working on \(job.noteName)?"
    alert.informativeText = "Finished work is kept, and you can start again later."
    alert.addButton(withTitle: "Keep working")
    alert.addButton(withTitle: "Quit")
    guard alert.runModal() == .alertSecondButtonReturn else { return .terminateCancel }
    app.jobs.stop(job.noteID)
    return app.inbox.prepareToQuit()
  }

  /// With work running, closing the window leaves the app in the Dock.
  func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { app.jobs.running == nil }
}

struct AppCommands: Commands {
  let app: AppModel
  var body: some Commands {
    CommandGroup(replacing: .newItem) {
      Button("Add Notes…") { app.addRequest += 1 }.keyboardShortcut("o").disabled(app.status == nil)
    }
    CommandGroup(after: .textEditing) {
      Button("Search") { app.searchRequest += 1 }.keyboardShortcut("k").disabled(app.status == nil)
    }
    CommandMenu("Go") {
      Button("New Articles") { app.selection = .newArticles }.keyboardShortcut("1")
        .disabled(app.status?.newArticles.isEmpty ?? true)
      Button("Next Notes to Check") {
        if let note = app.status?.notes.first(where: { $0.needsYou > 0 }) { app.selection = .note(note.noteId) }
      }
      .keyboardShortcut("2").disabled(!(app.status?.notes.contains { $0.needsYou > 0 } ?? false))
      Divider()
      Button("Open Vault in Obsidian") { if let path = app.status?.vaultPath { app.openInObsidian(path) } }
        .keyboardShortcut("o", modifiers: [.command, .shift]).disabled(app.status == nil)
    }
  }
}

/// Where the user's project lives. One project is the normal case.
enum ProjectLocation {
  private static let key = "projectPath"
  static var saved: URL {
    get {
      UserDefaults.standard.string(forKey: key).map { URL(fileURLWithPath: $0) }
        ?? FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Knowledge Compiler")
    }
    set { UserDefaults.standard.set(newValue.path, forKey: key) }
  }
}

/// Draws the window into a PNG without needing screen recording permission. It
/// hosts the same root view in its own off-screen window, so it never takes
/// focus from whoever is using the Mac.
@MainActor enum Snapshot {
  @ViewBuilder private static func root(_ app: AppModel) -> some View {
    switch LaunchOptions.current.panel {
    case "settings": SettingsView(app: app)
    case "welcome":
      Welcome(app: app, failure: EngineError(code: "missing_project", message: "")).foregroundStyle(Color.theme(Theme.text)).font(Theme.body)
    case "add": AddNotesSheet(pending: PendingImport([URL(fileURLWithPath: "/demo/Probability week 10.pdf")]), add: { _ in }, cancel: {})
    case "gallery": RichTextGallery(page: LaunchOptions.current.galleryPage)
    default: MainWindow(app: app)
    }
  }

  static func take(_ file: URL, app: AppModel, size: CGSize?, wait: Double) async {
    let window = NSWindow(
      contentRect: NSRect(origin: NSPoint(x: -6000, y: 0), size: size ?? CGSize(width: 1180, height: 760)),
      styleMask: [.titled, .closable, .miniaturizable, .resizable, .fullSizeContentView], backing: .buffered, defer: false)
    window.titlebarAppearsTransparent = true
    window.titleVisibility = .hidden
    window.contentView = NSHostingView(rootView: root(app))
    window.orderFrontRegardless()
    try? await Task.sleep(for: .seconds(wait))
    guard let view = window.contentView?.superview, let bitmap = view.bitmapImageRepForCachingDisplay(in: view.bounds) else { exit(1) }
    view.cacheDisplay(in: view.bounds, to: bitmap)
    do { try bitmap.representation(using: .png, properties: [:])?.write(to: file) } catch { exit(1) }
    exit(0)
  }
}
