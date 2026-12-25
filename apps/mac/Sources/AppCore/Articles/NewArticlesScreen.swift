import SwiftUI

/// Articles waiting to be added to the vault: read one, check it against the
/// notes, add it, and the next one is there.
struct NewArticlesScreen: View {
  let app: AppModel
  @State private var citations = CitationReader()
  private var inbox: ArticleInbox { app.inbox }

  var body: some View {
    GeometryReader { space in
      let panelOpen = citations.selectedID != nil
      VStack(spacing: 0) {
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
        news
      }
    }
    .background(Color.theme(Theme.surface))
    .readingKeys(press)
    .task(id: app.status?.newArticles) {
      await inbox.load()
      await ArticleRehearsal.run(app: app, citations: citations)
    }
    // Moving a file that was in the way happens outside the app, so look again
    // when the user comes back from doing it.
    .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in
      Task { await inbox.load() }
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
      Text("\(inbox.waiting.count) new articles").font(Theme.heading).monospacedDigit()
        .padding(.horizontal, Theme.lg + Theme.xs).padding(.top, Theme.topInset + 6).padding(.bottom, Theme.md)
      ScrollViewReader { scroll in
        ScrollView {
          LazyVStack(spacing: 2) {
            ForEach(inbox.waiting) { article in
              ReadingListRow(
                title: article.title, caption: caption(article), captionColor: article.canBeAdded ? Theme.muted : Theme.failed,
                isNew: !inbox.isRead(article), isSelected: article.id == inbox.selectedID
              ) { inbox.select(article.id) }
            }
          }
          .padding(.horizontal, Theme.sm).padding(.bottom, Theme.sm)
        }
        .onChange(of: inbox.selectedID) { _, id in if let id { scroll.scrollTo(id) } }
        .onAppear { if let id = inbox.selectedID { scroll.scrollTo(id) } }
      }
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

  /// A discard that can still be undone, or trouble with another article.
  @ViewBuilder private var news: some View {
    if let notice = inbox.notice {
      BottomLine(text: notice.message, button: "Show") { inbox.select(notice.articleID) }
    }
    if let last = inbox.discarded.last {
      let count = inbox.discarded.count
      BottomLine(text: count == 1 ? "Discarded \(last.title)" : "Discarded \(count) articles", button: "Undo", help: "Undo (⌘Z)") { inbox.undoDiscard() }
        .background {
          // Its own button, so that Command-Z still undoes typing elsewhere.
          Button("") { if let field = TypingField.current { field.undoManager?.undo() } else { inbox.undoDiscard() } }
            .keyboardShortcut("z").opacity(0).accessibilityHidden(true)
        }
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
          .buttonStyle(.quiet).keyboardShortcut(.delete, modifiers: .command).help("Discard (⌘⌫)")
        if article.canBeAdded {
          Button("Add to vault") { inbox.addSelected() }
            .buttonStyle(.primary).keyboardShortcut(.return, modifiers: .command).help("Add to vault (⌘↩)")
        } else if article.fileInTheWay {
          Button("Open that file") { app.openInObsidian(article.path) }.buttonStyle(.primary)
        }
      }
      if let before = article.before, before != article.markdown { changesLine }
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
    ArticleText(markdown: markdown, onCitation: { citations?.open($0) }, onLink: app.openLink)
      .frame(maxWidth: .infinity, maxHeight: .infinity)
  }
}
