import AppKit

/// Opens the Ollama app when work needs a model and nothing answers, so the
/// user doesn't have to remember to.
enum Ollama {
  static let bundleID = "com.electron.ollama"

  /// Returns once models can be reached, or when opening Ollama can't help.
  /// The job itself then explains what is wrong.
  @MainActor static func ensureRunning(_ engine: Engine) async {
    func answers() async -> Bool { (try? await engine.settings().ollamaRunning) ?? false }
    guard !Task.isCancelled else { return }
    if await answers() { return }
    guard !Task.isCancelled, NSRunningApplication.runningApplications(withBundleIdentifier: bundleID).isEmpty,
      let app = NSWorkspace.shared.urlForApplication(withBundleIdentifier: bundleID)
    else { return }
    let options = NSWorkspace.OpenConfiguration()
    options.activates = false
    options.hides = true
    options.addsToRecentItems = false
    guard (try? await NSWorkspace.shared.openApplication(at: app, configuration: options)) != nil else { return }
    for _ in 0..<40 where !Task.isCancelled {
      if await answers() { return }
      try? await Task.sleep(for: .milliseconds(500))
    }
  }
}
