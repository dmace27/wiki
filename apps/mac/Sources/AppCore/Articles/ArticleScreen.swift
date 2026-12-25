import SwiftUI

/// One article from the vault, to read. Its earlier versions open in place.
struct ArticleScreen: View {
  let app: AppModel
  let articleID: String
  @State private var reader: ArticleReader
  @State private var citations: CitationReader

  @MainActor init(app: AppModel, articleID: String, citations: CitationReader? = nil) {
    self.app = app
    self.articleID = articleID
    _reader = State(wrappedValue: ArticleReader(app: app, articleID: articleID))
    _citations = State(wrappedValue: citations ?? CitationReader())
  }

  var body: some View {
    GeometryReader { space in
      HStack(spacing: 0) {
        if let article = reader.article {
          if let history = reader.history {
            HistoryView(app: app, article: article, reader: reader, history: history)
          } else {
            reading(article)
            if citations.selectedID != nil {
              Edge(.vertical)
              CitationPanel(citations: citations).frame(width: ReadingLayout.panel(in: space.size.width))
            }
          }
        } else if let failure = reader.failure {
          EmptyNote("Couldn't open this article", detail: failure)
        }
      }
      .frame(maxWidth: .infinity, maxHeight: .infinity)
    }
    .background(Color.theme(Theme.surface))
    .readingKeys(press)
    // Runs again when the article is replaced, for example after an update is added.
    .task(id: app.status?.articles.first { $0.articleId == articleID }) {
      await reader.load()
      await ArticleRehearsal.run(reader: reader, citations: citations)
    }
    // The user may have edited it in Obsidian meanwhile.
    .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in
      Task { await reader.load() }
    }
  }

  private func press(_ key: ReadingKey) -> Bool {
    if let history = reader.history {
      switch key {
      case .up: Task { await history.step(-1) }
      case .down: Task { await history.step(1) }
      case .escape: reader.closeHistory()
      case .left, .right: return false
      }
      return true
    }
    switch key {
    case .left: return citations.step(-1)
    case .right: return citations.step(1)
    case .escape where citations.selectedID != nil:
      citations.close()
      return true
    default: return false
    }
  }

  private func reading(_ article: Article) -> some View {
    VStack(alignment: .leading, spacing: 0) {
      ArticleHeader(title: article.title) {
        Menu {
          Button("History") {
            citations.close()
            Task { await reader.openHistory() }
          }
        } label: { Image(systemName: "ellipsis") }
          .menuStyle(.button).buttonStyle(.quiet).menuIndicator(.hidden).fixedSize()
          .help("More").accessibilityLabel("More")
        Button("Open in Obsidian") { app.openInObsidian(article.path) }.buttonStyle(.primary)
      }
      ReadingText(app: app, markdown: article.markdown, citations: citations)
    }
    .frame(maxWidth: .infinity, maxHeight: .infinity)
    .onChange(of: article, initial: true) { citations.follow(article.markdown, engine: app.engine) }
  }
}

/// Earlier versions at the left, and what restoring the selected one changes.
private struct HistoryView: View {
  let app: AppModel
  let article: Article
  let reader: ArticleReader
  let history: VersionHistory

  var body: some View {
    HStack(spacing: 0) {
      VStack(alignment: .leading, spacing: 0) {
        Text("History").font(Theme.heading)
          .padding(.horizontal, Theme.lg + Theme.xs).padding(.top, Theme.topInset + 6).padding(.bottom, Theme.md)
        ScrollView {
          LazyVStack(spacing: 2) {
            ForEach(history.versions) { version in
              ReadingListRow(title: version.date, caption: version.current ? "Current" : nil, isSelected: version.id == history.selectedID) {
                Task { await history.select(version.id) }
              }
            }
          }
          .padding(.horizontal, Theme.sm)
        }
      }
      .frame(width: ReadingLayout.list)
      Edge(.vertical)
      VStack(alignment: .leading, spacing: 0) {
        ArticleHeader(title: article.title) {
          Button("Done") { reader.closeHistory() }.buttonStyle(.quiet).help("Done (Esc)")
          if history.selected?.current == false {
            Button("Restore this version") { Task { await reader.restore() } }
              .buttonStyle(.primary).disabled(!history.canRestore)
          }
        }
        if let failure = history.failure { ArticleMessage(text: failure, color: Theme.failed) }
        if let preview = history.preview {
          Text("Restoring replaces the whole file, including anything you added to it.").foregroundStyle(Color.theme(Theme.muted))
            .padding(.horizontal, Theme.xl).padding(.bottom, Theme.sm)
          ReadingText(app: app, markdown: preview.after, before: preview.before).id(preview.runId)
        } else if history.selected?.current == true {
          ReadingText(app: app, markdown: article.markdown)
        } else {
          Spacer(minLength: 0)
        }
      }
      .frame(maxWidth: .infinity, maxHeight: .infinity)
    }
  }
}
