import SwiftUI

/// Articles waiting to be added to the vault: read one, check it against the
/// notes, add it, and the next one is there.
struct NewArticlesScreen: View {
  let app: AppModel
  @State var citations = CitationReader()
  private var inbox: ArticleInbox { app.inbox }

  var body: some View {
    GeometryReader { space in
      let panelOpen = citations.selectedID != nil
      HStack(spacing: 0) {
        if let article = inbox.selected {
          if inbox.waiting.count > 1, ReadingLayout.fitsList(in: space.size.width, panelOpen: panelOpen) {
            list.frame(width: ReadingLayout.list)
            Edge(.vertical)
          }
          NewArticleView(app: app, article: article, citations: citations)
          if panelOpen {
            Edge(.vertical)
            CitationPanel(citations: citations).frame(width: ReadingLayout.panel(in: space.size.width))
          }
        } else if inbox.loaded {
          nothingWaiting
        }
      }
      .frame(maxWidth: .infinity, maxHeight: .infinity)
    }
    .background { undoKey }
    .background(Color.theme(Theme.surface))
    .readingKeys(press)
    .task(id: app.status?.newArticles) {
      await inbox.load()
      await ArticleRehearsal.run(app: app, citations: citations)
    }
    .onAppear { inbox.setOnScreen(true) }
    .onDisappear { inbox.setOnScreen(false) }
  }

  private func press(_ key: ReadingKey) -> Bool {
    switch key {
    case .up: return inbox.step(-1)
    case .down: return inbox.step(1)
    case .left: return citations.step(-1)
    case .right: return citations.step(1)
    case .escape:
      guard citations.selectedID != nil else { return false }
      citations.close()
      return true
    }
  }

  private var list: some View {
    VStack(alignment: .leading, spacing: 0) {
      ScrollViewReader { scroll in
        ScrollView {
          LazyVStack(spacing: 2) {
            ForEach(inbox.waiting) { article in
              ReadingListRow(
                title: article.title, caption: caption(article), captionColor: article.canBeAdded ? Theme.muted : Theme.failed,
                isNew: article.canBeAdded && !inbox.isRead(article), isSelected: article.id == inbox.selectedID
              ) { inbox.select(article.id) }
            }
          }
          .padding(.horizontal, Theme.sm).padding(.bottom, Theme.sm)
        }
        .onChange(of: inbox.selectedID) { _, id in if let id { scroll.scrollTo(id) } }
        .onAppear { if let id = inbox.selectedID { scroll.scrollTo(id) } }
      }
      // The first row sits level with the article's title.
      .padding(.top, Theme.topInset - 2)
      let read = inbox.readArticles.count
      if read > 1 {
        Edge(.horizontal)
        Button("Add \(read) read articles") { inbox.addRead() }
          .buttonStyle(.quiet).monospacedDigit().padding(Theme.sm)
      }
    }
  }

  private func caption(_ article: NewArticle) -> String? {
    if !article.canBeAdded { return "Can't be added" }
    return article.isUpdate ? "Changes" : nil
  }

  @ViewBuilder private var nothingWaiting: some View {
    if let failure = inbox.loadFailure {
      EmptyNote("Couldn't load the new articles", detail: failure) {
        Button("Try again") { Task { await inbox.load() } }.buttonStyle(.primary)
      }
    } else {
      let added = inbox.addedCount
      EmptyNote(added == 0 ? "No new articles" : "Added \(added) \(added == 1 ? "article" : "articles") to your vault") {
        if let vault = app.status?.vaultPath {
          Button("Open vault in Obsidian") { app.openInObsidian(vault) }.buttonStyle(.primary)
        }
      }
    }
  }

  /// Command-Z for the Undo in the toast. Typing elsewhere keeps its own undo.
  @ViewBuilder private var undoKey: some View {
    if !inbox.discarded.isEmpty {
      Button("") { if let field = TypingField.current { field.undoManager?.undo() } else { inbox.undoDiscard() } }
        .keyboardShortcut("z").opacity(0).accessibilityHidden(true)
    }
  }
}

/// The article being read, with its actions.
private struct NewArticleView: View {
  let app: AppModel
  let article: NewArticle
  let citations: CitationReader
  private var inbox: ArticleInbox { app.inbox }

  var body: some View {
    VStack(alignment: .leading, spacing: 0) {
      ArticleHeader(title: article.title) {
        Button("Discard", action: discard)
          .buttonStyle(.quiet).keyboardShortcut(.commandDelete).help("Discard (⌘⌫)")
        if article.canBeAdded {
          Button("Add to vault") { inbox.addSelected() }
            .buttonStyle(.primary).keyboardShortcut(.return, modifiers: .command).help("Add to vault (⌘↩)")
        } else if article.fileInTheWay {
          Button("Check again") { Task { await inbox.load(reportFailure: true) } }.buttonStyle(.quiet)
          Button("Open that file") { app.openInObsidian(article.path) }.buttonStyle(.primary)
        }
      }
      if let before = article.before, before != article.markdown { changesLine }
      if let failure = inbox.loadFailure { ArticleMessage(text: failure, color: Theme.failed) }
      message
      if let markdown = article.markdown {
        ReadingText(
          app: app, markdown: markdown, before: inbox.marksChanges ? article.before : nil, citations: citations
        )
        // A different article, or a new version of it, starts at the top.
        .id(article.proposalId + (article.token ?? ""))
      } else {
        Spacer(minLength: 0)
      }
    }
    .frame(maxWidth: .infinity, maxHeight: .infinity)
    .onChange(of: article, initial: true) {
      citations.follow(article.markdown ?? "", sources: article.sources, engine: app.engine)
    }
    .onChange(of: article.id) { citations.close() }
  }

  private var changesLine: some View {
    HStack(spacing: Theme.xs) {
      Text("Changes to an article in your vault").foregroundStyle(Color.theme(Theme.muted)).lineLimit(1)
      if !article.diff.isEmpty { RawDiffButton(diff: article.diff) }
      Button(inbox.marksChanges ? "Hide changes" : "Show changes") { inbox.marksChanges.toggle() }.buttonStyle(.quiet)
    }
    .padding(.horizontal, Theme.xl).padding(.bottom, Theme.xs)
  }

  @ViewBuilder private var message: some View {
    if article.fileInTheWay {
      let file = URL(fileURLWithPath: article.path).lastPathComponent
      ArticleMessage(text: "Your vault already has a file named \(file). Rename or move it, then come back to add this article.", color: Theme.failed)
    } else if !article.canBeAdded {
      ArticleMessage(text: invalid, color: Theme.failed)
    } else if inbox.wasReplaced(article) {
      ArticleMessage(text: "This article changed since you opened it. This is the new version.", color: Theme.check)
    } else if let failure = inbox.failure(of: article) {
      ArticleMessage(text: failure, color: Theme.failed)
    }
  }

  private var invalid: String {
    let reasons = article.problems.map { $0.hasSuffix(".") ? $0 : $0 + "." }
    return (["This article can't be added."] + reasons + ["Discard it, then write it again from your notes."]).joined(separator: " ")
  }

  private func discard() {
    if let field = TypingField.current { field.deleteToBeginningOfLine(nil) } else { inbox.discardSelected() }
  }
}

/// Article text wired to the citation panel and to other articles.
struct ReadingText: View {
  let app: AppModel
  let markdown: String
  var before: String?
  var citations: CitationReader?
  var body: some View {
    ArticleText(
      markdown: markdown, comparedTo: before, selectedCitation: citations?.selectedID,
      showsTitle: false, leading: Theme.xl,
      linkExists: { app.article(titled: $0) != nil }, onCitation: { citations?.open($0) }, onLink: app.openLink
    )
      .frame(maxWidth: .infinity, maxHeight: .infinity)
  }
}

/// The rendered comparison can hide comments, formatting and link destinations.
/// Present the engine's exact diff verbatim, without parsing it as Markdown.
struct RawDiffButton: View {
  let diff: String
  @State private var showing = false

  var body: some View {
    Button("Show raw diff") { showing = true }
      .buttonStyle(.quiet)
      .sheet(isPresented: $showing) {
        VStack(alignment: .trailing) {
          ScrollView([.horizontal, .vertical]) {
            Text(verbatim: diff).font(.system(.body, design: .monospaced))
              .textSelection(.enabled).fixedSize()
          }
          Button("Done") { showing = false }.keyboardShortcut(.cancelAction)
        }
        .padding().frame(width: 680, height: 460)
      }
  }
}
