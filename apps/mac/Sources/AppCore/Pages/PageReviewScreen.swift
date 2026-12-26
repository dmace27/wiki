import SwiftUI

/// Check a note's pages: the handwriting beside its text. Fills the space
/// under the note's header.
struct PageReviewScreen: View {
  let app: AppModel
  let noteID: String
  @State private var review: NoteReview
  @State private var zoom = PageZoom()
  @State private var text = PageTextActions()

  init(app: AppModel, noteID: String) {
    self.app = app
    self.noteID = noteID
    _review = State(initialValue: NoteReview(app: app, noteID: noteID))
  }

  var body: some View {
    Group {
      if let page = review.page, let edit = review.edit {
        VStack(spacing: 0) {
          if let path = page.imagePath {
            SplitPlanes {
              PageImageView(path: path, label: "Page \(page.pageNumber)", zoom: zoom, neighbors: neighbors)
            } right: {
              editor(page, edit)
            }
          } else {
            editor(page, edit)
          }
          Edge(.horizontal)
          PageBar(review: review, edit: edit, text: text)
            .zIndex(1)  // the strip's preview rises over the planes
        }
        .background { shortcuts }
      } else if let failure = review.loadFailure {
        EmptyNote("Couldn't open these pages", detail: failure) {
          Button("Try again") { Task { await review.reload() } }.buttonStyle(.quiet)
        }
      } else if review.isLoaded {
        EmptyNote(app.jobs.isBusy(noteID) ? "Pages appear here once they're read" : "These notes haven't been read yet")
      } else {
        Color.clear
      }
    }
    .task {
      await review.reload()
      await runLaunchOptions()
    }
    // Saved pages, new transcriptions, and other jobs all end in one of these.
    .onChange(of: app.status) { Task { await review.reload() } }
    .onChange(of: app.jobs.isBusy(noteID)) { Task { await review.reload() } }
    .onDisappear { review.keepDrafts() }
  }

  private func editor(_ page: Page, _ edit: PageEdit) -> some View {
    VStack(alignment: .leading, spacing: 0) {
      PageNotice(page: page, edit: edit)
      PageTextEditor(edit: edit, actions: text) { review.step($0) }
    }
    .frame(maxWidth: .infinity, maxHeight: .infinity)
    .background(Color.theme(Theme.surface))
  }

  /// The page after this one that needs the user, then the ones on either side.
  private var neighbors: [String] {
    var order: [Int] = []
    for index in [review.nextNeedingUser, review.index + 1, review.index - 1] {
      if let index, review.pages.indices.contains(index), !order.contains(index) { order.append(index) }
    }
    return order.compactMap { review.pages[$0].imagePath }
  }

  /// Zoom has keys but no buttons; the pinch is what most people use.
  private var shortcuts: some View {
    ZStack {
      Button("Zoom in") { zoom.zoom(by: 1.25) }.keyboardShortcut("=", modifiers: .command)
      Button("Zoom in") { zoom.zoom(by: 1.25) }.keyboardShortcut("+", modifiers: .command)
      Button("Zoom out") { zoom.zoom(by: 0.8) }.keyboardShortcut("-", modifiers: .command)
      Button("Fit page") { zoom.fit() }.keyboardShortcut("0", modifiers: .command)
    }
    .opacity(0)
    .allowsHitTesting(false)
    .accessibilityHidden(true)
  }

  private func runLaunchOptions() async {
    let options = PageLaunchOptions.current
    if let page = options.page { review.open(page - 1) }
    if let factor = options.zoom {
      try? await Task.sleep(for: .milliseconds(300))
      zoom.zoom(by: factor)
    }
    if let pause = options.tour {
      for index in review.pages.indices {
        review.open(index)
        try? await Task.sleep(for: .seconds(pause))
      }
    }
  }
}

/// The page image and its text, with a split that stays where it was dragged.
private struct SplitPlanes<Left: View, Right: View>: View {
  @ViewBuilder let left: Left
  @ViewBuilder let right: Right
  @AppStorage("pageSplit") private var saved = 0.55
  @State private var dragged: Double?
  private static var narrowest: CGFloat { 260 }

  var body: some View {
    GeometryReader { space in
      let room = max(space.size.width - 1, 1)
      let least = min(Self.narrowest, room / 2)
      let width = min(max(room * (dragged ?? saved), least), room - least).rounded()
      HStack(spacing: 0) {
        left.frame(width: width)
        Edge(.vertical)
          .overlay {
            Color.clear.frame(width: 11).contentShape(.rect)
              .pointerStyle(.columnResize)
              .gesture(DragGesture(minimumDistance: 1, coordinateSpace: .named("planes"))
                .onChanged { dragged = min(max($0.location.x, least), room - least) / room }
                .onEnded { _ in if let dragged { saved = dragged }; dragged = nil })
              .onTapGesture(count: 2) { saved = 0.55 }
              .accessibilityLabel("Split between page and text")
          }
          .zIndex(1)
        right.frame(maxWidth: .infinity)
      }
      .coordinateSpace(.named("planes"))
    }
  }
}

/// One line above the text, only when there is something to know.
private struct PageNotice: View {
  let page: Page
  let edit: PageEdit

  var body: some View {
    if let offer = edit.offer {
      row(offer.reason == .pageChanged
        ? "This page changed. Your text is still here."
        : "A better transcription is ready.", color: Theme.check) {
        Button(offer.reason == .pageChanged ? "Show new text" : "Use it") { edit.takeOffer() }
          .buttonStyle(.quiet).fixedSize().help("Undo brings your text back")
      }
    } else if page.state == .failed, page.suggestion == nil {
      row("This page couldn't be read. Type what's on it.", color: Theme.failed)
    } else if page.state == .blank {
      row("This page looks blank.", color: Theme.muted)
    } else if page.needsYou, page.suggestion?.wholePageUnchecked == true {
      row("Compare every line. The first reading was too rough to help.", color: Theme.check)
    }
  }

  private func row(_ words: String, color: NSColor, @ViewBuilder action: () -> some View = { EmptyView() }) -> some View {
    HStack(spacing: Theme.sm) {
      Text(words).font(Theme.body).foregroundStyle(Color.theme(color)).fixedSize(horizontal: false, vertical: true)
      Spacer(minLength: 0)
      action()
    }
    .padding(.leading, Theme.xl).padding(.trailing, Theme.md)
    .padding(.top, Theme.lg)
  }
}

/// Where the user is, where else to go, and the next step.
private struct PageBar: View {
  let review: NoteReview
  let edit: PageEdit
  let text: PageTextActions

  var body: some View {
    HStack(spacing: Theme.md) {
      HStack(spacing: 0) {
        Button { review.step(-1) } label: { Image(systemName: "chevron.left") }
          .keyboardShortcut("[", modifiers: .command)
          .help("Previous page (⌘[)").accessibilityLabel("Previous page")
          .disabled(review.index == 0)
        Button { review.step(1) } label: { Image(systemName: "chevron.right") }
          .keyboardShortcut("]", modifiers: .command)
          .help("Next page (⌘])").accessibilityLabel("Next page")
          .disabled(review.index == review.pages.count - 1)
      }
      .buttonStyle(.quiet)
      Text("\(review.index + 1) of \(review.pages.count)")
        .font(Theme.body).monospacedDigit().foregroundStyle(Color.theme(Theme.muted)).fixedSize()
      PageEdgeStrip(marks: marks, current: review.index) { review.open($0) }
      if edit.text.doubtCount > 0 {
        Button { text.goToNextDoubt() } label: {
          Text("\(edit.text.doubtCount) doubtful").foregroundStyle(Color.theme(Theme.check))
        }
          .buttonStyle(.quiet)
          .keyboardShortcut("j", modifiers: .command)
          .help("Next doubtful line (⌘J)").fixedSize()
      }
      nextStep.fixedSize()
    }
    .padding(.horizontal, Theme.md)
    .frame(height: 52)
    .background(Color.theme(Theme.canvas))
  }

  private var marks: [PageEdgeStrip.Mark] {
    review.pages.map { page in
      let isUnsaved = review.unsaved.contains(page.pageNumber)
      let kind: PageEdgeStrip.Mark.Kind = !review.needsUser(page) ? .settled : page.state == .failed ? .failed : .check
      let words = switch page.state {
      case _ where isUnsaved && kind != .settled: "not saved"
      case .failed where kind == .failed && page.suggestion == nil: "couldn't be read"
      case _ where page.needsYou && kind != .settled: "to check"
      case .blank: "blank"
      case .ready: "ready"
      default: "checked"
      }
      return .init(number: page.pageNumber, kind: kind, words: words, imagePath: page.imagePath)
    }
  }

  @ViewBuilder private var nextStep: some View {
    if let page = review.page, review.needsUser(page), page.state == .failed, !edit.isEdited, edit.text.isBlank {
      // No key and no blue: whoever is pressing Cmd-Return down a notebook must
      // not empty a page that has writing on it.
      Button("Nothing on it") { review.confirm() }
        .buttonStyle(.quiet).help("Mark this page as empty")
    } else if let page = review.page, review.needsUser(page) {
      Button(edit.isEdited ? "Save" : "Looks right") {
        // Holding the keys down would confirm pages nobody has seen.
        if NSApp.currentEvent?.type == .keyDown, NSApp.currentEvent?.isARepeat == true { return }
        review.confirm()
      }
        .buttonStyle(.primary)
        .keyboardShortcut(.return, modifiers: .command)
        .help(edit.isEdited ? "Save this page (⌘↩)" : "Mark this page checked (⌘↩)")
    } else if review.nextNeedingUser != nil {
      Button("Next to check") { review.openNextNeedingUser() }
        .buttonStyle(.quiet).keyboardShortcut(.return, modifiers: .command)
        .help("Open the next page that needs you (⌘↩)")
    } else if review.hasCheckedPages {
      Label("Every page is checked", systemImage: "checkmark")
        .font(Theme.strong).foregroundStyle(Color.theme(Theme.muted))
    }
  }
}
