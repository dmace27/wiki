import SwiftUI

struct MainWindow: View {
  let app: AppModel
  @State private var pending: PendingImport?
  @State private var dropping = false

  var body: some View {
    Group {
      if let failure = app.openFailure { Welcome(app: app, failure: failure) }
      else if app.status != nil { project }
      else { Color.clear }  // Opening takes a moment; a spinner would only flash.
    }
    .background(Color.theme(Theme.canvas))
    .foregroundStyle(Color.theme(Theme.text))
    .font(Theme.body)
    .tint(.theme(Theme.primary))
    .overlay(alignment: .bottom) { ToastView(app: app) }
    .ignoresSafeArea()
    .sheet(item: $pending) { waiting in
      AddNotesSheet(pending: waiting, add: { add($0) }, cancel: { pending = nil })
    }
    .onChange(of: app.filesToAdd, initial: true) {
      if !app.filesToAdd.isEmpty { ask(app.filesToAdd); app.filesToAdd = [] }
    }
    .onChange(of: app.addRequest) { choose() }
  }

  private var project: some View {
    HStack(spacing: 0) {
      Sidebar(app: app, addNotes: choose)
      Edge(.vertical)
      Group {
        switch app.selection {
        case .note(let id): NoteScreen(app: app, noteID: id).id(id)
        case .newArticles: NewArticlesScreen(app: app)
        case .article(let id): ArticleScreen(app: app, articleID: id).id(id)
        case nil:
          EmptyNote("Drop your notes here", detail: "PDF, Markdown, or text") {
            Button("Choose files", action: choose).buttonStyle(.primary)
          }
        }
      }
      .frame(maxWidth: .infinity, maxHeight: .infinity)
    }
    .overlay {
      if dropping {
        Rectangle().strokeBorder(Color.theme(Theme.primary), lineWidth: 3).background(Color.theme(Theme.surface).opacity(0.85))
          .overlay { Text("Add to your notes").font(Theme.title).tracking(-0.5) }
          .allowsHitTesting(false)
      }
    }
    .dropDestination(for: URL.self) { files, _ in ask(files) } isTargeted: { dropping = $0 }
  }

  private func choose() {
    let panel = NSOpenPanel()
    panel.allowsMultipleSelection = true
    panel.allowedContentTypes = PendingImport.types
    panel.prompt = "Add"
    if panel.runModal() == .OK { ask(panel.urls) }
  }

  @discardableResult private func ask(_ files: [URL]) -> Bool {
    let usable = files.filter(PendingImport.accepts)
    guard !usable.isEmpty else {
      app.show(EngineError(code: "invalid_input", message: "Only PDF, Markdown, and text files can be added."))
      return false
    }
    let waiting = PendingImport(usable)
    if waiting.needsQuestion { pending = waiting } else { add(waiting) }
    return true
  }

  private func add(_ waiting: PendingImport) {
    pending = nil
    Engine.startWrite { await app.importFiles(waiting.files, handwritten: waiting.handwritten) }
  }
}

/// A short message that leaves by itself. Errors stay until dismissed.
private struct ToastView: View {
  let app: AppModel
  var body: some View {
    if let toast = app.toast {
      HStack(spacing: Theme.sm) {
        if toast.isError { Image(systemName: "exclamationmark.triangle.fill").foregroundStyle(Color.theme(Theme.failed)) }
        Text(toast.message).textSelection(.enabled).lineLimit(4)
        if let action = toast.action { Button(action.title) { action.run(); app.toast = nil }.buttonStyle(.quiet) }
        Button { app.toast = nil } label: { Image(systemName: "xmark") }.buttonStyle(.quiet).accessibilityLabel("Dismiss")
      }
      .padding(.leading, Theme.lg).padding(.trailing, Theme.xs).padding(.vertical, Theme.xs)
      .background(Color.theme(Theme.surface), in: .rect(cornerRadius: Theme.panelRadius))
      .overlay(RoundedRectangle(cornerRadius: Theme.panelRadius).strokeBorder(Color.theme(Theme.border)))
      .frame(maxWidth: 560).padding(.bottom, Theme.xl + 40)
      .task(id: toast.id) {
        guard !toast.isError else { return }
        try? await Task.sleep(for: .seconds(4))
        if !Task.isCancelled, app.toast?.id == toast.id { app.toast = nil }
      }
    }
  }
}
