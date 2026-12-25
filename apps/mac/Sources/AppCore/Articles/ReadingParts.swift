import AppKit
import SwiftUI

/// Widths shared by both article screens.
enum ReadingLayout {
  static let list: CGFloat = 220
  static func panel(in width: CGFloat) -> CGFloat { min(420, max(300, width * 0.42)) }
  /// With a source page open, the article needs the list's space in all but
  /// the widest windows.
  static func fitsList(in width: CGFloat, panelOpen: Bool) -> Bool { !panelOpen || width >= 1240 }
}

/// Title at the left, actions at the right. When both don't fit on one line the
/// actions stay in the corner and the title gets the full width below them.
struct ArticleHeader<Actions: View>: View {
  let title: String
  @ViewBuilder let actions: Actions

  var body: some View {
    ViewThatFits(in: .horizontal) {
      HStack(alignment: .top, spacing: Theme.lg) {
        titleText.lineLimit(1).fixedSize()
        Spacer(minLength: 0)
        buttons
      }
      VStack(alignment: .leading, spacing: Theme.sm) {
        HStack { Spacer(minLength: 0); buttons }
        titleText.lineLimit(3).fixedSize(horizontal: false, vertical: true)
          .frame(maxWidth: .infinity, alignment: .leading).help(title)
      }
    }
    .padding(.top, Theme.topInset).padding(.horizontal, Theme.xl).padding(.bottom, Theme.sm)
  }

  private var titleText: some View {
    Text(title).font(Theme.title).tracking(-0.5).accessibilityAddTraits(.isHeader)
  }
  private var buttons: some View { HStack(spacing: Theme.xs) { actions }.fixedSize() }
}

/// A sentence about the article on screen: what is wrong, or what changed.
struct ArticleMessage: View {
  let text: String
  let color: NSColor
  var body: some View {
    Label { Text(text).fixedSize(horizontal: false, vertical: true).textSelection(.enabled) } icon: {
      Image(systemName: "exclamationmark.triangle").foregroundStyle(Color.theme(color))
    }
    .padding(.horizontal, Theme.md).padding(.vertical, Theme.sm)
    .frame(maxWidth: .infinity, alignment: .leading)
    .background(Color.theme(Theme.tint(color)), in: .rect(cornerRadius: Theme.controlRadius))
    .padding(.horizontal, Theme.xl).padding(.bottom, Theme.sm)
  }
}

/// One line along the bottom about something that just happened.
struct BottomLine: View {
  let text: String
  let button: String
  var help = ""
  let action: () -> Void
  var body: some View {
    VStack(spacing: 0) {
      Edge(.horizontal)
      HStack(spacing: Theme.sm) {
        Text(text).lineLimit(1).truncationMode(.middle)
        Button(button, action: action).buttonStyle(.quiet).foregroundStyle(Color.theme(Theme.primary)).help(help)
        Spacer(minLength: 0)
      }
      .padding(.leading, Theme.xl).padding(.trailing, Theme.lg).frame(height: 48)
    }
    .background(Color.theme(Theme.surface))
  }
}

/// A row in the narrow list at the left of an article.
struct ReadingListRow: View {
  let title: String
  var caption: String?
  var captionColor = Theme.muted
  /// Not looked at yet: heavier, with a dot.
  var isNew = false
  let isSelected: Bool
  let action: () -> Void
  @State private var hovering = false

  var body: some View {
    Button(action: action) {
      HStack(alignment: .firstTextBaseline, spacing: Theme.sm) {
        VStack(alignment: .leading, spacing: 2) {
          Text(title).font(isNew ? Theme.strong : Theme.body).lineLimit(2)
          if let caption { Text(caption).font(Theme.caption).foregroundStyle(Color.theme(captionColor)) }
        }
        Spacer(minLength: 0)
        if isNew { Circle().fill(Color.theme(Theme.ready)).frame(width: 7, height: 7) }
      }
      .padding(.horizontal, Theme.md).padding(.vertical, Theme.sm)
      .background(Color.theme(Theme.hover).opacity(isSelected ? 1 : hovering ? 0.6 : 0), in: .rect(cornerRadius: Theme.controlRadius))
      .contentShape(.rect)
    }
    .buttonStyle(.plain)
    .onHover { hovering = $0 }
    .help(title)
    .accessibilityAddTraits(isSelected ? .isSelected : [])
    .accessibilityValue(isNew ? "Not read yet" : "")
  }
}

// MARK: Links

extension AppModel {
  /// The article a `[[Title]]` link names, if the vault has it.
  func article(titled title: String) -> ArticleSummary? {
    // A link may point at a heading: [[Title#Heading]].
    let name = title.split(separator: "#").first.map(String.init)?.trimmingCharacters(in: .whitespaces) ?? ""
    return status?.articles.first { $0.title.compare(name, options: .caseInsensitive) == .orderedSame }
  }

  func openLink(_ title: String) {
    if let article = article(titled: title) { selection = .article(article.articleId) }
  }
}

// MARK: Keyboard

enum ReadingKey { case up, down, left, right, escape }

extension View {
  /// Arrow keys and Escape for a reading screen. `handle` returns false for a
  /// key it has no use for, which then does what it normally would.
  func readingKeys(_ handle: @escaping (ReadingKey) -> Bool) -> some View { modifier(ReadingKeys(handle: handle)) }
}

private struct ReadingKeys: ViewModifier {
  let handle: (ReadingKey) -> Bool
  @FocusState private var focused: Bool

  func body(content: Content) -> some View {
    content
      .background(TextKeyCatcher(handle: handle))
      .focusable().focusEffectDisabled().focused($focused)
      .onKeyPress(keys: [.upArrow, .downArrow, .leftArrow, .rightArrow, .escape], phases: [.down, .repeat]) { press in
        guard press.modifiers.isDisjoint(with: [.command, .option, .control, .shift]) else { return .ignored }
        let key: ReadingKey = switch press.key {
        case .upArrow: .up
        case .downArrow: .down
        case .leftArrow: .left
        case .rightArrow: .right
        default: .escape
        }
        return handle(key) ? .handled : .ignored
      }
      .onAppear {
        // Whoever is moving through the sidebar with the arrow keys keeps them.
        if NSApp?.currentEvent?.type != .keyDown { focused = true }
      }
  }
}

/// Selectable text takes the arrow keys for itself after a click. This hands
/// them back to the screen, but only for text inside it that can't be edited.
private struct TextKeyCatcher: NSViewRepresentable {
  let handle: (ReadingKey) -> Bool
  func makeNSView(context: Context) -> Catcher { Catcher() }
  func updateNSView(_ view: Catcher, context: Context) { view.handle = handle }
  static func dismantleNSView(_ view: Catcher, coordinator: ()) { view.stop() }

  final class Catcher: NSView {
    var handle: (ReadingKey) -> Bool = { _ in false }
    private var monitor: Any?

    override func hitTest(_ point: NSPoint) -> NSView? { nil }

    override func viewDidMoveToWindow() {
      stop()
      guard window != nil else { return }
      monitor = NSEvent.addLocalMonitorForEvents(matching: .keyDown) { [weak self] event in
        guard let self, wants(event), let key = Self.key(event), handle(key) else { return event }
        return nil
      }
    }

    func stop() {
      if let monitor { NSEvent.removeMonitor(monitor) }
      monitor = nil
    }

    private func wants(_ event: NSEvent) -> Bool {
      guard event.window === window, event.modifierFlags.isDisjoint(with: [.command, .option, .control, .shift]),
        let text = window?.firstResponder as? NSTextView, !text.isEditable else { return false }
      return convert(bounds, to: nil).intersects(text.convert(text.visibleRect, to: nil))
    }

    private static func key(_ event: NSEvent) -> ReadingKey? {
      switch event.keyCode {
      case 126: .up
      case 125: .down
      case 123: .left
      case 124: .right
      case 53: .escape
      default: nil
      }
    }
  }
}

/// Text the user is typing in, if any. Command-Delete and Command-Z mean
/// something else there.
@MainActor enum TypingField {
  static var current: NSTextView? {
    (NSApp?.keyWindow?.firstResponder as? NSTextView).flatMap { $0.isEditable ? $0 : nil }
  }
}
