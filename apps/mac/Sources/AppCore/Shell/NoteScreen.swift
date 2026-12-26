import SwiftUI

/// One imported file: check its pages, then choose what to write from it.
struct NoteScreen: View {
  enum Part: Hashable { case pages, concepts }
  let app: AppModel
  let noteID: String
  @State private var part: Part?

  @State private var review: NoteReview
  @State private var checkedDrafts = false

  init(app: AppModel, noteID: String) {
    self.app = app
    self.noteID = noteID
    _review = State(initialValue: NoteReview(app: app, noteID: noteID))
  }

  var body: some View {
    Group {
      if checkedDrafts { screen } else { Color.clear }
    }
    .onAppear {
      review.discoverDrafts()
      checkedDrafts = true
    }
  }

  @ViewBuilder private var screen: some View {
    if let note = app.note(noteID) {
      let pending = min(note.pages.total, note.needsYou + review.additionalChecks)
      let shown: Part = review.unsaved.isEmpty ? (part ?? defaultPart(note, pending: pending)) : .pages
      VStack(spacing: 0) {
        header(note, shown: shown, pending: pending)
        Edge(.horizontal)
        content(note, shown: shown)
      }
      // Follow the work: when the last page is checked, concepts are next.
      .onChange(of: pending == 0) { part = nil }
    } else {
      EmptyNote("These notes aren't in the project anymore")
    }
  }

  private func defaultPart(_ note: Note, pending: Int) -> Part {
    guard note.wasRead, pending == 0 else { return .pages }
    switch app.jobs.job(for: noteID)?.kind {
    case .read, .suggest: return note.conceptsFound ? .concepts : .pages
    default: return .concepts
    }
  }

  private func header(_ note: Note, shown: Part, pending: Int) -> some View {
    HStack(spacing: Theme.sm) {
      VStack(alignment: .leading, spacing: 2) {
        Text(note.name).font(Theme.title).tracking(-0.5).lineLimit(1).truncationMode(.middle)
          .accessibilityAddTraits(.isHeader)
        Text(NoteScreen.caption(note, job: app.jobs.job(for: noteID), running: app.jobs.running?.noteID == noteID, pending: pending))
          .font(Theme.caption.monospacedDigit()).foregroundStyle(Color.theme(Theme.muted))
      }
      Spacer(minLength: Theme.lg)
      if note.wasRead {
        HStack(spacing: 2) {
          Button("Pages") { part = .pages }.buttonStyle(.quiet(selected: shown == .pages))
          Button("Concepts") { part = .concepts }.buttonStyle(.quiet(selected: shown == .concepts))
            .disabled(!review.unsaved.isEmpty)
            .help(review.unsaved.isEmpty ? "Concepts" : "Save your page edits first")
        }
      }
      if app.jobs.isBusy(noteID) {
        Button("Stop") { app.jobs.stop(noteID) }.buttonStyle(.quiet).help(app.jobs.job(for: noteID)?.stopMessage ?? "Stop")
      } else { menu(note) }
    }
    .padding(.leading, Theme.xl).padding(.trailing, Theme.md)
    .frame(height: 76)
    .background(Color.theme(Theme.surface))
    .overlay(alignment: .bottom) {
      if let job = app.jobs.running, job.noteID == noteID { ProgressLine(job.fraction) }
    }
  }

  /// One line that says where these notes stand.
  static func caption(_ note: Note, job: Job?, running: Bool, pending: Int? = nil) -> String {
    if let job { return running ? job.headline : "Waiting for other notes to finish" }
    if !note.wasRead { return "Not read yet" }
    let total = note.pages.total == 1 ? "1 page" : "\(note.pages.total) pages"
    let count = pending ?? note.needsYou
    if count > 0 { return "\(count) of \(total) to check" }
    return note.handwritten ? "\(total), all checked" : total
  }

  @ViewBuilder private func menu(_ note: Note) -> some View {
    if note.wasRead {
      Menu {
        if note.withoutSuggestion > 0 {
          Button("Transcribe \(note.withoutSuggestion) \(note.withoutSuggestion == 1 ? "page" : "pages")") { app.start(.suggest, for: noteID) }
        }
        if note.pages.failed > 0 {
          Button("Read \(note.pages.failed) unreadable \(note.pages.failed == 1 ? "page" : "pages") again") { app.start(.read(retryFailed: true), for: noteID) }
        }
        Button(note.conceptsFound ? "Find concepts again" : "Find concepts") { app.start(.findConcepts, for: noteID) }
          .disabled(note.pages.ready == 0 || !review.unsaved.isEmpty)
      } label: { Image(systemName: "ellipsis") }
        .menuStyle(.button).buttonStyle(.quiet).menuIndicator(.hidden).fixedSize()
        .help("More").accessibilityLabel("More")
    }
  }

  @ViewBuilder private func content(_ note: Note, shown: Part) -> some View {
    if let failure = app.jobs.failures[noteID] {
      HStack(spacing: Theme.sm) {
        Image(systemName: "exclamationmark.triangle.fill").foregroundStyle(Color.theme(Theme.failed))
        Text(failure).lineLimit(3).textSelection(.enabled).help(failure)
        Spacer()
        Button { app.jobs.dismissFailure(noteID) } label: { Image(systemName: "xmark") }
          .buttonStyle(.quiet).accessibilityLabel("Dismiss")
      }
      .padding(.leading, Theme.xl).padding(.trailing, Theme.md).padding(.vertical, Theme.xs)
      .background(Color.theme(Theme.tint(Theme.failed)))
    }
    if !note.wasRead {
      if app.jobs.isBusy(noteID) {
        EmptyNote("Reading your notes", detail: "You can use other notes meanwhile.")
      } else {
        EmptyNote("These notes haven't been read yet") {
          Button("Read notes") { app.start(.read(retryFailed: false), for: noteID) }
            .buttonStyle(.primary).keyboardShortcut(.return)
        }
      }
    } else if shown == .pages {
      PageReviewScreen(app: app, noteID: noteID, review: review)
    } else {
      ConceptsPane(app: app, note: note)
    }
  }
}
