import AppKit
import SwiftUI
import Testing
@testable import AppCore

/// The whole screen in an off-screen window, driven by real events.
@MainActor @Suite(.serialized) struct PageScreenTests {
  let app = AppModel(project: URL(fileURLWithPath: "/demo/\(UUID())"), isDemo: true, transport: { DemoTransport(.normal, step: 0) })
  let window = NSWindow(contentRect: NSRect(x: -4000, y: 0, width: 900, height: 600), styleMask: [.titled], backing: .buffered, defer: false)

  private func opened() async throws -> PageTextView {
    _ = NSApplication.shared
    await app.open()
    window.isReleasedWhenClosed = false
    let review = NoteReview(app: app, noteID: "nt_prob8")
    window.contentView = NSHostingView(rootView: PageReviewScreen(app: app, noteID: review.noteID, review: review))
    window.orderFrontRegardless()
    try await settle { self.text != nil && self.text!.string.contains("Conditional") }
    return try #require(text)
  }
  private var text: PageTextView? { find(window.contentView) }
  private func find<T: NSView>(_ view: NSView?) -> T? {
    guard let view else { return nil }
    return view as? T ?? view.subviews.lazy.compactMap { find($0) }.first
  }
  private func settle(line: Int = #line, _ done: () -> Bool) async throws {
    for _ in 0..<100 where !done() { try await Task.sleep(for: .milliseconds(20)) }
    try #require(done(), "line \(line), page \(text?.edit?.pageNumber ?? 0)")
  }
  private func press(_ keys: String, code: UInt16, command: Bool = false) {
    let event = NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: command ? .command : [], timestamp: 0, windowNumber: window.windowNumber,
                                 context: nil, characters: keys, charactersIgnoringModifiers: keys, isARepeat: false, keyCode: code)!
    if !command || !window.performKeyEquivalent(with: event) { window.sendEvent(event) }
  }
  /// What a click leaves behind. A real one can't run here: AppKit's mouse
  /// tracking stops the main run loop, which ends the test process early.
  private func click(_ view: PageTextView, line: Int) {
    let start = view.string.components(separatedBy: "\n").prefix(line).reduce(0) { $0 + $1.utf16.count + 1 }
    view.setSelectedRange(NSRange(location: start, length: 0))
    view.openSelectedLines()
  }

  @Test func clickTypeSaveAndTurnPages() async throws {
    let view = try await opened()
    defer { window.close() }
    #expect(window.firstResponder === view)

    click(view, line: 3)
    #expect(view.active == 3...3)
    press("Q", code: 12)
    #expect(view.edit!.text.lines[3].text.contains("Q"))

    press("\u{1b}", code: 53)
    #expect(view.active == nil)
    press("j", code: 38, command: true)
    #expect(view.active == 4...4)  // the doubtful line

    press("\r", code: 36, command: true)
    try await settle { view.edit?.pageNumber == 8 }
    try await settle { app.note("nt_prob8")?.needsYou == 7 }
    #expect(try await app.engine.pages(of: "nt_prob8").pages[5].text.contains("Q"))

    press("[", code: 33, command: true)
    try await settle { view.edit?.pageNumber == 7 }
    press("\u{F703}", code: 124)  // right arrow, nobody typing
    try await settle { view.edit?.pageNumber == 8 }

    // An unreadable page isn't emptied by the key that confirms the others.
    press("]", code: 30, command: true)
    try await settle { view.edit?.pageNumber == 9 }
    press("\r", code: 36, command: true)
    try await Task.sleep(for: .milliseconds(100))
    #expect(view.edit?.pageNumber == 9)
    press("H", code: 4)  // just type
    #expect(view.edit!.text.string == "H")
  }
}
