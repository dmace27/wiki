import AppKit
import SwiftUI

enum Appearance: String, CaseIterable {
  case system = "System", light = "Light", dark = "Dark"
  static let key = "appearance"
  static var saved: Appearance { UserDefaults.standard.string(forKey: key).flatMap(Appearance.init) ?? .system }
  @MainActor func apply() {
    NSApp.appearance = switch self {
    case .system: nil
    case .light: NSAppearance(named: .aqua)
    case .dark: NSAppearance(named: .darkAqua)
    }
  }
}

struct SettingsView: View {
  let app: AppModel
  @AppStorage(Appearance.key) private var appearance = Appearance.system
  @AppStorage(AppModel.releaseKey) private var releasesModels = true
  @State private var settings: EngineSettings?
  @State private var health: Health?
  @State private var vault: VaultCheck?
  @State private var busy = false

  var body: some View {
    ScrollView {
      VStack(alignment: .leading, spacing: Theme.xl) {
        section("Appearance") {
          Picker("", selection: $appearance) { ForEach(Appearance.allCases, id: \.self) { Text($0.rawValue).tag($0) } }
            .pickerStyle(.segmented).labelsHidden().frame(width: 240)
            .onChange(of: appearance) { appearance.apply() }
        }
        section("Project") {
          Text((app.engine.project.path as NSString).abbreviatingWithTildeInPath).foregroundStyle(Color.theme(Theme.muted)).textSelection(.enabled)
          HStack(spacing: Theme.xs) {
            Button("Show in Finder") { NSWorkspace.shared.activateFileViewerSelecting([app.engine.project]) }
            Button("Open another") { openAnother() }.disabled(app.jobs.running != nil)
          }
          .buttonStyle(.quiet).padding(.leading, -10)
        }
        section("Local models") {
          if let settings {
            model("Transcribes pages", settings.pageModel, settings) { save(write: settings.writeModel, page: $0) }
            model("Writes articles", settings.writeModel, settings) { save(write: $0, page: settings.pageModel) }
            if !settings.ollamaRunning { Text("Ollama isn't running. Open it to read or write.").foregroundStyle(Color.theme(Theme.check)) }
          }
          Toggle("Free their memory when work is done", isOn: $releasesModels).toggleStyle(.checkbox)
        }
        section("Setup") {
          if let health {
            ForEach(health.checks) { check in
              HStack(alignment: .firstTextBaseline, spacing: Theme.sm) {
                Image(systemName: icon(check.outcome)).foregroundStyle(Color.theme(color(check.outcome)))
                VStack(alignment: .leading, spacing: 2) {
                  Text(check.name).font(Theme.strong)
                  Text(check.hint.isEmpty ? check.detail : "\(check.detail). \(check.hint)").font(Theme.caption)
                    .foregroundStyle(Color.theme(Theme.muted)).textSelection(.enabled)
                }
              }
            }
          }
          if let vault {
            Text(vault.issues.isEmpty ? "All \(vault.articlesChecked) articles are fine." : "\(vault.issues.count) things to look at in the vault:")
            ForEach(vault.issues.indices, id: \.self) { index in
              let issue = vault.issues[index]
              Text("\(issue.title.isEmpty ? "" : issue.title + ": ")\(issue.message) \(issue.fix)").font(Theme.caption)
                .foregroundStyle(Color.theme(Theme.muted)).textSelection(.enabled)
            }
          }
          HStack(spacing: Theme.xs) {
            Button("Check again") { run { health = try await app.engine.health() } }
            Button("Check vault") { run { vault = try await app.engine.checkVault() } }
            Button("Rebuild search") { run { try await app.engine.reindexVault(); app.say("Search is up to date") } }
          }
          .buttonStyle(.quiet).padding(.leading, -10).disabled(busy)
        }
      }
      .padding(Theme.xl).frame(maxWidth: .infinity, alignment: .leading)
    }
    .frame(width: 520, height: 600)
    .background(Color.theme(Theme.surface)).foregroundStyle(Color.theme(Theme.text)).font(Theme.body)
    .tint(.theme(Theme.primary))
    .task {
      settings = try? await app.engine.settings()
      health = try? await app.engine.health()
    }
  }

  private func section(_ title: String, @ViewBuilder _ content: () -> some View) -> some View {
    VStack(alignment: .leading, spacing: Theme.sm) {
      Text(title).font(Theme.heading).accessibilityAddTraits(.isHeader)
      content()
    }
  }

  private func model(_ title: String, _ current: String, _ settings: EngineSettings, _ choose: @escaping (String) -> Void) -> some View {
    HStack {
      Text(title)
      Spacer()
      Picker(title, selection: Binding(get: { current }, set: choose)) {
        // A model that was removed stays visible, so the setting isn't a mystery.
        ForEach(settings.installedModels.contains(current) ? settings.installedModels : [current] + settings.installedModels, id: \.self) { Text($0).tag($0) }
      }
      .labelsHidden().frame(width: 230)
    }
  }

  private func save(write: String, page: String) { run { settings = try await app.engine.saveSettings(writeModel: write, pageModel: page) } }
  private func run(_ work: @escaping () async throws -> Void) {
    busy = true
    Task { do { try await work() } catch { app.show(error) }; busy = false }
  }
  private func openAnother() {
    let panel = NSOpenPanel()
    panel.canChooseFiles = false
    panel.canChooseDirectories = true
    panel.canCreateDirectories = true
    if panel.runModal() == .OK, let url = panel.url { Task { await app.openProject(url) } }
  }
  private func icon(_ outcome: String) -> String {
    switch outcome { case "ok": "checkmark.circle.fill"; case "failed": "xmark.octagon.fill"; case "warning": "exclamationmark.triangle.fill"; default: "minus.circle" }
  }
  private func color(_ outcome: String) -> NSColor {
    switch outcome { case "ok": Theme.ready; case "failed": Theme.failed; case "warning": Theme.check; default: Theme.muted }
  }
}
