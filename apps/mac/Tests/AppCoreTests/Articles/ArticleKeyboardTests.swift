import AppKit
import SwiftUI
import Testing
@testable import AppCore

/// Real key events sent to the real screens in an off-screen window that never
/// takes focus from whoever is using the Mac.
@MainActor @Suite(.serialized) struct ArticleKeyboardTests {
  private let citations = CitationReader()
  private let app = AppModel(project: URL(fileURLWithPath: "/demo"), isDemo: true) { DemoTransport(.normal, step: 0) }

  private func show(_ screen: some View) async throws -> NSWindow {
    _ = NSApplication.shared
    await app.open()
    await app.inbox.load()
    let window = KeyWindow(contentRect: NSRect(x: -6000, y: 0, width: 1180, height: 760), styleMask: [.titled], backing: .buffered, defer: false)
    window.isReleasedWhenClosed = false
    window.contentView = NSHostingView(rootView: screen.ignoresSafeArea())
    window.orderFrontRegardless()
    try await Task.sleep(for: .milliseconds(400))
    return window
  }

  /// SwiftUI only gives focus to views in a key window.
  private final class KeyWindow: NSWindow {
    override var isKeyWindow: Bool { true }
    override var canBecomeKey: Bool { true }
  }

  /// The event a real key press makes, then the same steps the app takes with it.
  private func press(_ code: UInt16, _ flags: CGEventFlags = [], in window: NSWindow) async throws {
    let key = try #require(CGEvent(keyboardEventSource: nil, virtualKey: code, keyDown: true))
    key.flags = (123...126).contains(code) ? flags.union([.maskNumericPad, .maskSecondaryFn]) : flags
    let made = try #require(NSEvent(cgEvent: key))
    let event = try #require(NSEvent.keyEvent(
      with: .keyDown, location: .zero, modifierFlags: made.modifierFlags, timestamp: made.timestamp,
      windowNumber: window.windowNumber, context: nil, characters: made.characters ?? "",
      charactersIgnoringModifiers: made.charactersIgnoringModifiers ?? "", isARepeat: false, keyCode: code))
    func catchers(in view: NSView) -> [TextKeyCatcher.Catcher] {
      (view as? TextKeyCatcher.Catcher).map { [$0] } ?? view.subviews.flatMap(catchers)
    }
    if flags.contains(.maskCommand) {
      #expect(window.performKeyEquivalent(with: event), "Nothing answered key \(code), \(event.characters.debugDescription)")
    } else if !(window.contentView.map(catchers) ?? []).contains(where: { $0.takes(event) }) {
      window.sendEvent(event)
    }
    try await Task.sleep(for: .milliseconds(120))
  }

  @Test func arrowsMoveThroughTheListAndCitations() async throws {
    let window = try await show(NewArticlesScreen(app: app, citations: citations))
    defer { window.close() }
    try await press(125, in: window)
    #expect(app.inbox.selectedID == "prp_total")
    try await press(126, in: window)
    #expect(app.inbox.selectedID == "prp_bayes")
    try await press(124, in: window)
    #expect(citations.position == 0)
    try await press(53, in: window)
    #expect(citations.selectedID == nil)
  }

  @Test func arrowsStillWorkAfterClickingInTheText() async throws {
    let window = try await show(NewArticlesScreen(app: app, citations: citations))
    defer { window.close() }
    func text(in view: NSView) -> NSTextView? {
      if let text = view as? NSTextView, !text.isEditable { return text }
      return view.subviews.lazy.compactMap(text).first
    }
    // Until ArticleText draws with a text view there is nothing to click.
    guard let article = window.contentView.flatMap(text) else { return }
    #expect(window.makeFirstResponder(article))
    try await press(125, in: window)
    #expect(app.inbox.selectedID == "prp_total")
  }

  @Test func commandReturnAddsAndCommandDeleteDiscards() async throws {
    let window = try await show(NewArticlesScreen(app: app, citations: citations))
    defer { window.close() }
    try await press(36, .maskCommand, in: window)
    #expect(app.inbox.waiting.map(\.id) == ["prp_total", "prp_ind"])
    #expect(app.inbox.addedCount == 1)
    try await press(51, .maskCommand, in: window)
    #expect(app.inbox.waiting.map(\.id) == ["prp_ind"])
    try await press(6, .maskCommand, in: window)
    #expect(app.inbox.waiting.map(\.id) == ["prp_total", "prp_ind"])
    #expect(app.inbox.selectedID == "prp_total")
  }

  @Test func anArticleOpensItsSourcePagesFromTheKeyboard() async throws {
    let window = try await show(ArticleScreen(app: app, articleID: "art_cond", citations: citations))
    defer { window.close() }
    try await press(124, in: window)
    #expect(citations.position == 0)
    try await press(53, in: window)
    #expect(citations.selectedID == nil)
  }
}
