import AppKit
import SwiftUI

/// Lets buttons and shortcuts outside the text act on it.
@MainActor final class PageTextActions {
  fileprivate(set) weak var view: PageTextView?
  func goToNextDoubt() { view?.goToNextDoubt() }
}

/// The scrolling, editable text of one page.
struct PageTextEditor: NSViewRepresentable {
  let edit: PageEdit
  let actions: PageTextActions
  let onTurnPage: (Int) -> Void

  func makeNSView(context: Context) -> NSScrollView {
    let scroll = TextScrollView()
    scroll.drawsBackground = false
    scroll.hasVerticalScroller = true
    scroll.autohidesScrollers = true
    scroll.scrollerStyle = .overlay
    let view = FocusingTextView()
    scroll.documentView = view
    actions.view = view
    return scroll
  }

  func updateNSView(_ scroll: NSScrollView, context: Context) {
    guard let view = scroll.documentView as? PageTextView else { return }
    _ = edit.revision  // observed, so the view follows changes from elsewhere
    view.onTurnPage = onTurnPage
    view.show(edit)
  }
}

/// Gives the text the plane's width, and at least its height, so the space
/// under a short page is clickable too.
private final class TextScrollView: NSScrollView {
  override func tile() {
    super.tile()
    guard let text = documentView as? PageTextView, contentSize.width > 0 else { return }
    text.minSize = NSSize(width: 0, height: contentSize.height)
    if text.frame.width != contentSize.width || text.frame.height < contentSize.height {
      text.setFrameSize(NSSize(width: contentSize.width, height: max(text.frame.height, contentSize.height)))
      text.sizeToFit()
    }
  }
}

/// Takes the keyboard when the pages appear, so the arrow keys work at once,
/// but never takes it from something else the user is using.
private final class FocusingTextView: PageTextView {
  override func viewDidMoveToWindow() {
    super.viewDidMoveToWindow()
    if let window, window.firstResponder === window { window.makeFirstResponder(self) }
    if let line = PageLaunchOptions.current.editLine {
      DispatchQueue.main.async { [self] in beginEditing(at: TextPoint(line: line - 1, offset: 0)) }
    }
  }
}
