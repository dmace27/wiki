import SwiftUI

/// Which concepts to write about. The user picks from what was found, or types
/// their own.
struct ConceptsPane: View {
  let app: AppModel
  let note: Note
  @State private var list: ConceptList?
  @State private var picked: Set<String> = []
  @State private var typed: [String] = []
  @State private var draft = ""

  var body: some View {
    Group {
      if let job = app.jobs.job(for: note.noteId), job.kind == .findConcepts {
        EmptyNote("Finding the concepts in these notes")
      } else if let list {
        if list.found { concepts(list) } else { start }
      } else { Color.clear }
    }
    .frame(maxWidth: .infinity, maxHeight: .infinity)
    .background(Color.theme(Theme.surface))
    // Reload when a find or a write changes the project, not on a timer.
    .task(id: Reload(status: app.status, busy: app.jobs.isBusy(note.noteId))) { await load() }
  }

  private struct Reload: Equatable { var status: ProjectStatus?; var busy: Bool }

  private var start: some View {
    EmptyNote(
      note.pages.ready == 0 ? "Check a page first" : "Find the concepts in these notes",
      detail: note.pages.ready == 0 ? "Articles are only written from pages you've checked."
        : note.needsYou > 0 ? "\(note.needsYou) unchecked \(note.needsYou == 1 ? "page" : "pages") will be left out." : nil
    ) {
      if note.pages.ready > 0 {
        Button("Find concepts") { app.start(.findConcepts, for: note.noteId) }
          .buttonStyle(.primary)
      }
    }
  }

  private func concepts(_ list: ConceptList) -> some View {
    let all = list.concepts + typed.map { Concept(title: $0, pages: [], action: .create, articleId: nil) }
    let chosen = all.filter { picked.contains($0.title) && $0.action != .waiting }.map(\.title)
    return VStack(spacing: 0) {
      ScrollView {
        LazyVStack(alignment: .leading, spacing: 2) {
          if list.stale {
            Text("These notes changed since the concepts were found.").foregroundStyle(Color.theme(Theme.check)).padding(Theme.sm)
          } else if list.incomplete == true {
            Text("Some pages were skipped or couldn’t be searched. Check any remaining pages, then find concepts again.")
              .foregroundStyle(Color.theme(Theme.check)).padding(Theme.sm)
          }
          ForEach(all) { concept in
            ConceptRow(concept: concept, picked: picked.contains(concept.title)) {
              if concept.action == .waiting { app.selection = .newArticles }
              else if picked.remove(concept.title) == nil { picked.insert(concept.title) }
            }
          }
          TextField("Add your own", text: $draft).textFieldStyle(.plain)
            .padding(.leading, 41).frame(height: 40).onSubmit(addTyped)
        }
        .frame(maxWidth: 620).padding(.vertical, Theme.lg).padding(.horizontal, Theme.lg)
        .frame(maxWidth: .infinity)
      }
      Edge(.horizontal)
      HStack(spacing: Theme.sm) {
        if list.incomplete == true && !list.stale {
          Button("Find concepts again") { app.start(.findConcepts, for: note.noteId) }
            .disabled(app.jobs.isBusy(note.noteId))
        }
        Spacer()
        if list.stale {
          Button("Find concepts again") { app.start(.findConcepts, for: note.noteId) }.buttonStyle(.primary)
        } else {
          Button(chosen.count == 1 ? "Write 1 article" : "Write \(chosen.count) articles") {
            app.start(.write(titles: chosen, version: list.versionId ?? ""), for: note.noteId)
            picked = []
          }
          .buttonStyle(.primary)
          .disabled(chosen.isEmpty || app.jobs.isBusy(note.noteId))
        }
      }
      .padding(.horizontal, Theme.lg).frame(height: 56)
    }
  }

  private func addTyped() {
    let title = draft.trimmingCharacters(in: .whitespacesAndNewlines)
    guard !title.isEmpty else { return }
    let known = (list?.concepts.map(\.title) ?? []) + typed
    if let match = known.first(where: { $0.localizedCaseInsensitiveCompare(title) == .orderedSame }) { picked.insert(match) }
    else { typed.append(title); picked.insert(title) }
    draft = ""
  }

  private func load() async {
    do {
      let fresh = try await app.engine.concepts(of: note.noteId)
      guard !Task.isCancelled else { return }
      if fresh != list {
        // New concepts start picked. Changes to existing articles don't: they
        // often only reword what is already there.
        if list == nil || list?.concepts.map(\.title) != fresh.concepts.map(\.title) {
          picked = app.jobs.isBusy(note.noteId) ? [] : Set(fresh.concepts.filter { $0.action == .create }.map(\.title))
        }
        typed.removeAll { title in fresh.concepts.contains { $0.title == title } }
        list = fresh
      }
    } catch { app.show(error) }
  }
}

private struct ConceptRow: View {
  let concept: Concept
  let picked: Bool
  let toggle: () -> Void
  @State private var hovering = false
  var body: some View {
    Button(action: toggle) {
      HStack(spacing: Theme.md) {
        Image(systemName: concept.action == .waiting ? "circle.dotted" : picked ? "checkmark.circle.fill" : "circle")
          .font(.system(size: 16)).foregroundStyle(Color.theme(picked ? Theme.primary : Theme.muted))
        Text(concept.title).font(Theme.strong).lineLimit(1)
        Spacer(minLength: Theme.md)
        Text(note).font(Theme.caption.monospacedDigit())
          .foregroundStyle(Color.theme(concept.action == .waiting ? Theme.ready : Theme.muted))
      }
      .padding(.horizontal, 10).frame(height: 40)
      .background(Color.theme(Theme.hover).opacity(hovering ? 1 : 0), in: .rect(cornerRadius: Theme.controlRadius))
      .contentShape(.rect)
    }
    .buttonStyle(.plain).onHover { hovering = $0 }
    .accessibilityAddTraits(picked ? .isSelected : [])
  }
  private var note: String {
    let pages = concept.pages.isEmpty ? "" : (concept.pages.count == 1 ? "Page " : "Pages ") + PageRange.text(concept.pages)
    switch concept.action {
    case .create: return pages
    case .update: return pages.isEmpty ? "Has an article" : "Has an article, \(pages.lowercased())"
    case .waiting: return "Written, waiting for you"
    }
  }
}

enum PageRange {
  /// `[1, 2, 3, 7]` reads as "1–3, 7".
  static func text(_ pages: [Int]) -> String {
    var runs: [ClosedRange<Int>] = []
    for page in Set(pages).sorted() {
      if let last = runs.last, page == last.upperBound + 1 { runs[runs.count - 1] = last.lowerBound...page }
      else { runs.append(page...page) }
    }
    return runs.map { $0.count == 1 ? "\($0.lowerBound)" : "\($0.lowerBound)–\($0.upperBound)" }.joined(separator: ", ")
  }
}
