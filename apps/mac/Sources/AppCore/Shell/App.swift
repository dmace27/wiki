import AppKit
import SwiftUI

/// Launch options, for development and screenshots:
///   --demo [empty|normal|large]   invented project, nothing is saved
///   --project PATH                open this project
///   --screen new|note:ID|article:ID|gallery[:lines|article|diff|fonts]
///   --appearance light|dark       --size WxH
///   --snapshot FILE.png           draw the window to a file and quit
///   --wait SECONDS                time to settle before the snapshot
struct LaunchOptions {
  static let current = LaunchOptions(CommandLine.arguments)
  var demo: DemoTransport.Size?
  var project: URL?
  var screen: Selection?
  /// Text and math samples instead of the app, for looking at them closely.
  var gallery: String?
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
      case "gallery": gallery = parts.count == 2 ? parts[1] : "lines"
      default: self.screen = .newArticles
      }
    }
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
    if let appearance = options.appearance { NSApp.appearance = appearance }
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

  func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { app.jobs.running == nil }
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
  static func take(_ file: URL, app: AppModel, size: CGSize?, wait: Double) async {
    let window = NSWindow(
      contentRect: NSRect(origin: NSPoint(x: -6000, y: 0), size: size ?? CGSize(width: 1180, height: 760)),
      styleMask: [.titled, .closable, .miniaturizable, .resizable, .fullSizeContentView], backing: .buffered, defer: false)
    window.titlebarAppearsTransparent = true
    window.titleVisibility = .hidden
    if let gallery = LaunchOptions.current.gallery {
      window.contentView = NSHostingView(rootView: RichTextGallery(page: gallery))
    } else {
      window.contentView = NSHostingView(rootView: MainWindow(app: app))
    }
    window.orderFrontRegardless()
    try? await Task.sleep(for: .seconds(wait))
    guard let view = window.contentView?.superview, let bitmap = view.bitmapImageRepForCachingDisplay(in: view.bounds) else { exit(1) }
    view.cacheDisplay(in: view.bounds, to: bitmap)
    do { try bitmap.representation(using: .png, properties: [:])?.write(to: file) } catch { exit(1) }
    exit(0)
  }
}
