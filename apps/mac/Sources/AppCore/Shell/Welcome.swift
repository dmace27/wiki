import AppKit
import SwiftUI

/// Shown when no project can be opened: first launch, a moved folder, or a
/// project made by an older version.
struct Welcome: View {
  let app: AppModel
  let failure: EngineError
  @State private var folder: URL
  @State private var working = false

  init(app: AppModel, failure: EngineError) {
    self.app = app
    self.failure = failure
    _folder = State(initialValue: app.engine.project)
  }

  var body: some View {
    VStack(alignment: .leading, spacing: Theme.lg) {
      Text(title).font(Theme.title).tracking(-0.5)
      if failure.code == "missing_project" {
        HStack(spacing: Theme.sm) {
          Image(systemName: "folder").foregroundStyle(Color.theme(Theme.muted))
          Text((folder.path as NSString).abbreviatingWithTildeInPath).lineLimit(1).truncationMode(.middle)
          Button("Change") { choose() }.buttonStyle(.quiet)
        }
      } else if failure.code != "needs_setup" {
        Text(failure.message).foregroundStyle(Color.theme(Theme.muted)).textSelection(.enabled)
      }
      HStack(spacing: Theme.sm) {
        Button(button) {
          working = true
          Engine.startWrite { await app.switchProject(to: folder); working = false }
        }
        .buttonStyle(.primary).keyboardShortcut(.defaultAction).disabled(working)
        if failure.code != "missing_project" { Button("Choose another folder") { choose() }.buttonStyle(.quiet) }
      }
    }
    .frame(maxWidth: 440, alignment: .leading)
    .frame(maxWidth: .infinity, maxHeight: .infinity)
    .background(Color.theme(Theme.surface))
  }

  private var title: String {
    switch failure.code {
    case "missing_project": "Where should your notes and articles live?"
    case "needs_setup": "This project was made by an older version"
    default: "Couldn't open your project"
    }
  }
  private var button: String {
    switch failure.code {
    case "missing_project": "Use this folder"
    case "needs_setup": "Update it"
    default: "Try again"
    }
  }

  private func choose() {
    let panel = NSOpenPanel()
    panel.canChooseFiles = false
    panel.canChooseDirectories = true
    panel.canCreateDirectories = true
    panel.prompt = "Choose"
    if panel.runModal() == .OK, let url = panel.url { folder = url }
  }
}
