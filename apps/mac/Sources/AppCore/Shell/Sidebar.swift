import SwiftUI

/// Everything in the project, with a mark on whatever needs the user.
struct Sidebar: View {
  let app: AppModel
  let addNotes: () -> Void
  @State private var query = ""
  @State private var hits: [SearchResults.Hit] = []
  @FocusState private var searching: Bool

  var body: some View {
    VStack(spacing: 0) {
      HStack {
        Spacer()
        Button(action: addNotes) { Image(systemName: "plus") }
          .buttonStyle(.quiet).help("Add notes (⌘O)").accessibilityLabel("Add notes")
      }
      .padding(.trailing, Theme.sm).frame(height: 44)

      searchField.padding(.horizontal, Theme.md).padding(.bottom, Theme.md)

      ScrollViewReader { scroller in
        ScrollView {
          LazyVStack(alignment: .leading, spacing: 1) { rows }
            .padding(.horizontal, Theme.sm).padding(.bottom, Theme.lg)
        }
        .scrollIndicators(.never)
        .focusable().focusEffectDisabled()
        .onMoveCommand { direction in
          guard let next = Self.neighbor(of: app.selection, direction, in: order) else { return }
          app.selection = next
          scroller.scrollTo(next)
        }
      }
    }
    .frame(width: Theme.sidebarWidth)
    .background(Color.theme(Theme.surface))
    .onChange(of: app.searchRequest) { searching = true }
    .task(id: query) { await search() }
  }

  /// Every row, top to bottom, as the arrow keys visit them.
  private var order: [Selection] {
    (query.isEmpty && app.status?.newArticles.isEmpty == false ? [.newArticles] : [])
      + filtered(app.status?.notes ?? [], by: \.name).map { .note($0.noteId) }
      + filtered(app.status?.articles ?? [], by: \.title).map { .article($0.articleId) }
  }

  static func neighbor(of current: Selection?, _ direction: MoveCommandDirection, in order: [Selection]) -> Selection? {
    guard direction == .up || direction == .down, !order.isEmpty else { return nil }
    guard let current, let index = order.firstIndex(of: current) else { return order.first }
    let next = index + (direction == .down ? 1 : -1)
    return order.indices.contains(next) ? order[next] : nil
  }

  private var searchField: some View {
    HStack(spacing: Theme.sm) {
      Image(systemName: "magnifyingglass").foregroundStyle(Color.theme(Theme.muted))
      TextField("Search", text: $query).textFieldStyle(.plain).focused($searching)
        .onExitCommand { query = ""; searching = false }
        .onSubmit(openFirstResult)
      if !query.isEmpty {
        Button { query = "" } label: { Image(systemName: "xmark.circle.fill") }
          .buttonStyle(.plain).foregroundStyle(Color.theme(Theme.muted)).accessibilityLabel("Clear search")
      }
    }
    .padding(.horizontal, 10).frame(height: 32)
    .background(Color.theme(Theme.canvas), in: .rect(cornerRadius: Theme.controlRadius))
    .overlay {
      if searching { RoundedRectangle(cornerRadius: Theme.controlRadius).strokeBorder(Color.theme(Theme.primary), lineWidth: 2) }
    }
  }

  @ViewBuilder private var rows: some View {
    if query.isEmpty, let waiting = app.status?.newArticles.count, waiting > 0 {
      SidebarRow(title: "New articles", selected: app.selection == .newArticles, strong: true) {
        CountMark(count: waiting, color: Theme.ready, meaning: "waiting")
      } action: { app.selection = .newArticles }
      .padding(.bottom, Theme.md)
    }
    let notes = filtered(app.status?.notes ?? [], by: \.name)
    if !notes.isEmpty {
      SidebarHeading("Notes")
      ForEach(notes) { note in
        NoteRow(app: app, note: note).id(Selection.note(note.noteId))
      }
    }
    let articles = filtered(app.status?.articles ?? [], by: \.title)
    if !articles.isEmpty {
      SidebarHeading("Articles").padding(.top, notes.isEmpty ? 0 : Theme.lg)
      ForEach(articles) { article in
        SidebarRow(title: article.title, selected: app.selection == .article(article.articleId)) {
        } action: { app.selection = .article(article.articleId) }
        .id(Selection.article(article.articleId))
      }
    }
    let mentions = hits.filter { hit in !articles.contains { $0.articleId == hit.articleId } }
    if !query.isEmpty, !mentions.isEmpty {
      SidebarHeading("Mentioned in").padding(.top, articles.isEmpty && notes.isEmpty ? 0 : Theme.lg)
      ForEach(mentions) { hit in
        SidebarRow(title: hit.title, selected: app.selection == .article(hit.articleId)) {
        } action: { app.selection = .article(hit.articleId) }
      }
    }
    if !query.isEmpty, notes.isEmpty, articles.isEmpty, mentions.isEmpty {
      Text("Nothing found").foregroundStyle(Color.theme(Theme.muted)).padding(.horizontal, Theme.sm)
    }
  }

  private func filtered<T>(_ items: [T], by name: KeyPath<T, String>) -> [T] {
    query.isEmpty ? items : items.filter { $0[keyPath: name].localizedCaseInsensitiveContains(query) }
  }

  /// Names filter at once; article text is searched when typing pauses.
  private func search() async {
    guard query.count >= 2 else { hits = []; return }
    try? await Task.sleep(for: .milliseconds(180))
    guard !Task.isCancelled else { return }
    let found = (try? await app.engine.search(query)) ?? []
    if !Task.isCancelled { hits = found }
  }

  private func openFirstResult() {
    if let note = filtered(app.status?.notes ?? [], by: \.name).first { app.selection = .note(note.noteId) }
    else if let article = filtered(app.status?.articles ?? [], by: \.title).first { app.selection = .article(article.articleId) }
    else if let hit = hits.first { app.selection = .article(hit.articleId) }
  }
}

private struct SidebarHeading: View {
  let title: String
  init(_ title: String) { self.title = title }
  var body: some View {
    Text(title).font(Theme.heading).padding(.horizontal, Theme.sm).padding(.bottom, Theme.xs)
      .accessibilityAddTraits(.isHeader)
  }
}

/// A number that asks for something. Zero never shows.
struct CountMark: View {
  let count: Int
  let color: NSColor
  let meaning: String
  var body: some View {
    Text("\(count)").font(Theme.captionStrong.monospacedDigit()).foregroundStyle(Color.theme(color))
      .padding(.horizontal, 7).frame(minWidth: 22, minHeight: 18)
      .background(Color.theme(Theme.tint(color)), in: .capsule)
      .accessibilityLabel("\(count) \(meaning)")
  }
}

struct SidebarRow<Trailing: View>: View {
  let title: String
  let selected: Bool
  var strong = false
  var detail: String?
  var progress: Double??
  @ViewBuilder let trailing: Trailing
  let action: () -> Void
  @State private var hovering = false

  var body: some View {
    Button(action: action) {
      VStack(alignment: .leading, spacing: 5) {
        HStack(spacing: Theme.sm) {
          Text(title).font(strong || selected ? Theme.strong : Theme.body).lineLimit(1).truncationMode(.middle)
          Spacer(minLength: 0)
          trailing
        }
        if let detail { Text(detail).font(Theme.caption.monospacedDigit()).foregroundStyle(Color.theme(Theme.muted)).lineLimit(1) }
        if let progress { ProgressLine(progress) }
      }
      .padding(.horizontal, Theme.sm).padding(.vertical, 6).frame(minHeight: 30)
      .background(Color.theme(Theme.hover).opacity(selected ? 1 : hovering ? 0.6 : 0), in: .rect(cornerRadius: 6))
      .contentShape(.rect)
    }
    .buttonStyle(.plain)
    .onHover { hovering = $0 }
    .help(title)
    .accessibilityAddTraits(selected ? .isSelected : [])
  }
}

/// A note: its name, and either what is happening to it or what it needs.
private struct NoteRow: View {
  let app: AppModel
  let note: Note
  var body: some View {
    let running = app.jobs.running.flatMap { $0.noteID == note.noteId ? $0 : nil }
    let queued = running == nil && app.jobs.isBusy(note.noteId)
    SidebarRow(
      title: note.name, selected: app.selection == .note(note.noteId),
      detail: running?.headline ?? (queued ? "Waiting its turn" : nil),
      progress: running.map(\.fraction)
    ) {
      if app.jobs.failures[note.noteId] != nil {
        Image(systemName: "exclamationmark.triangle.fill").foregroundStyle(Color.theme(Theme.failed)).accessibilityLabel("Something went wrong")
      } else if note.needsYou > 0, running == nil {
        CountMark(count: note.needsYou, color: Theme.check, meaning: "pages to check")
      }
    } action: { app.selection = .note(note.noteId) }
  }
}
