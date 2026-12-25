import AppKit
import Testing
@testable import AppCore

/// Drives the real text view through the same calls the keyboard makes.
@MainActor @Suite struct PageTextViewTests {
  let view = PageTextView()
  let edit: PageEdit
  let scroll = NSScrollView(frame: NSRect(x: 0, y: 0, width: 420, height: 300))

  init() {
    edit = Self.edit("first\nso $x^2$ holds\nlast", flags: [2])
    view.setFrameSize(NSSize(width: 420, height: 300))
    scroll.documentView = view
    view.show(edit)
  }
  static func edit(_ text: String, flags: [Int] = []) -> PageEdit {
    PageEdit(Page(pageId: "p", pageNumber: 1, imagePath: nil, text: "", textSha256: "1", state: .toCheck, suggestion: .init(
      text: text, wholePageUnchecked: false, flags: flags.map { .init(line: $0, reasons: ["why"], readAs: []) })))
  }
  private func at(_ line: Int, _ offset: Int) { view.beginEditing(at: .init(line: line, offset: offset)) }
  private func type(_ text: String) { view.insertText(text, replacementRange: NSRange(location: NSNotFound, length: 0)) }
  private func press(_ command: Selector) { view.doCommand(by: command) }
  private var caret: TextPoint? { edit.selection?.head }

  @Test func nothingIsEditableUntilALineIsChosen() {
    #expect(!view.isEditable && view.active == nil)
    #expect(!view.shouldChangeText(in: NSRange(location: 0, length: 1), replacementString: "x"))
    #expect(edit.text.string == "first\nso $x^2$ holds\nlast")
  }

  @Test func onlyTheCurrentLineIsSource() {
    at(1, 0)
    #expect(view.active == 1...1)
    #expect(view.string.contains("$x^2$"))
    press(#selector(NSResponder.moveDown(_:)))
    #expect(view.active == 2...2)
    press(#selector(NSResponder.moveUp(_:)))
    press(#selector(NSResponder.moveUp(_:)))
    #expect(view.active == 0...0)
  }

  @Test func typingChangesTheLine() {
    at(0, 5)
    type("!")
    type("?")
    #expect(edit.text.lines[0].text == "first!?")
    #expect(caret == .init(line: 0, offset: 7))
    #expect(edit.isEdited)
  }

  @Test func returnSplitsAndBackspaceJoins() {
    at(1, 3)
    press(#selector(NSResponder.insertNewline(_:)))
    #expect(edit.text.string == "first\nso \n$x^2$ holds\nlast")
    #expect(caret == .init(line: 2, offset: 0) && view.active == 2...2)
    press(#selector(NSResponder.deleteBackward(_:)))
    #expect(edit.text.string == "first\nso $x^2$ holds\nlast")
    #expect(caret == .init(line: 1, offset: 3))
    #expect(edit.text.flags.map(\.line) == [2])
  }

  @Test func joiningNeverEatsADrawnFormula() {
    view.show(Self.edit("$a+b$\ntext"))
    let edit = view.edit!
    at(1, 0)
    press(#selector(NSResponder.deleteWordBackward(_:)))
    #expect(edit.text.string == "$a+b$text")
    edit.undo()
    view.show(edit)
    at(0, 5)
    press(#selector(NSResponder.deleteForward(_:)))
    #expect(edit.text.string == "$a+b$text")
  }

  @Test func pastingSeveralLinesWorks() {
    at(0, 5)
    type(" one\r\ntwo\rthree")
    #expect(edit.text.string == "first one\ntwo\nthree\nso $x^2$ holds\nlast")
    #expect(view.active == 2...2 && caret == .init(line: 2, offset: 5))
    #expect(edit.text.flags.map(\.line) == [4])
    view.undo(nil)
    #expect(edit.text.string == "first\nso $x^2$ holds\nlast" && edit.text.flags.map(\.line) == [2])
    view.redo(nil)
    #expect(edit.text.lines.count == 5)
  }

  @Test func shiftMovesOneEndOfTheSelection() {
    at(1, 2)
    press(#selector(NSResponder.moveDownAndModifySelection(_:)))
    #expect(view.active == 1...2 && edit.selection?.anchor == .init(line: 1, offset: 2))
    press(#selector(NSResponder.moveUpAndModifySelection(_:)))
    #expect(view.active == 1...1 && view.selectedRange().length == 0)
    press(#selector(NSResponder.moveUpAndModifySelection(_:)))
    #expect(view.active == 0...1 && edit.selection?.anchor == .init(line: 1, offset: 2))
  }

  @Test func upAndDownKeepTheColumn() {
    view.show(Self.edit("a long first line\n$x$\na long third line"))
    at(0, 12)
    press(#selector(NSResponder.moveDown(_:)))
    #expect(view.active == 1...1)
    press(#selector(NSResponder.moveDown(_:)))
    #expect(abs(view.edit!.selection!.head.offset - 12) <= 1)
    press(#selector(NSResponder.moveUp(_:)))
    press(#selector(NSResponder.moveUp(_:)))
    #expect(view.edit!.selection!.head == .init(line: 0, offset: 12))
  }

  @Test func selectingEverythingAndTypingReplacesIt() {
    at(0, 0)
    press(#selector(NSResponder.selectAll(_:)))
    #expect(view.active == 0...2)
    type("x")
    #expect(edit.text.string == "x" && view.active == 0...0)
    view.undo(nil)
    #expect(edit.text.string == "first\nso $x^2$ holds\nlast")
  }

  @Test func escapeLeavesAndKeepsTheText() {
    at(2, 4)
    type("s")
    press(#selector(NSResponder.cancelOperation(_:)))
    #expect(view.active == nil && !view.isEditable && edit.selection == nil)
    #expect(edit.text.lines[2].text == "lasts")
  }

  @Test func composedCharactersArriveWhole() {
    at(0, 5)
    view.setMarkedText("´", selectedRange: NSRange(location: 1, length: 0), replacementRange: view.selectedRange())
    type("é")
    #expect(edit.text.lines[0].text == "firsté")
  }

  @Test func theNextDoubtOpensItsLine() {
    view.goToNextDoubt()
    #expect(view.active == 1...1)
  }

  @Test func anEmptyPageCanBeTyped() {
    view.show(Self.edit(""))
    at(0, 0)
    type("a")
    press(#selector(NSResponder.insertNewline(_:)))
    type("b")
    #expect(view.edit!.text.string == "a\nb")
  }

  /// Random edits, checked after every step against what the view shows.
  @Test func theViewNeverDriftsFromTheText() {
    var random = SeededRandom(state: 42)
    let commands: [Selector] = [
      #selector(NSResponder.moveUp(_:)), #selector(NSResponder.moveDown(_:)), #selector(NSResponder.moveLeft(_:)),
      #selector(NSResponder.moveRight(_:)), #selector(NSResponder.insertNewline(_:)), #selector(NSResponder.deleteBackward(_:)),
      #selector(NSResponder.deleteForward(_:)), #selector(NSResponder.deleteWordBackward(_:)), #selector(NSResponder.moveDownAndModifySelection(_:)),
      #selector(NSResponder.moveWordLeftAndModifySelection(_:)), #selector(NSResponder.deleteToBeginningOfLine(_:)),
    ]
    at(1, 0)
    for _ in 0..<600 {
      switch Int.random(in: 0..<10, using: &random) {
      case 0: type("$y$\nz")
      case 1...3: type("k")
      case 4: view.undo(nil)
      case 5: view.redo(nil)
      default: press(commands.randomElement(using: &random)!)
      }
      let shown = view.string.components(separatedBy: "\n")
      #expect(shown.count == edit.text.lines.count)
      guard let active = view.active, shown.count == edit.text.lines.count else { Issue.record("lost the caret"); return }
      for line in active { #expect(shown[line] == edit.text.lines[line].text) }
    }
  }
}

private struct SeededRandom: RandomNumberGenerator {
  var state: UInt64
  mutating func next() -> UInt64 {
    state ^= state << 13; state ^= state >> 7; state ^= state << 17
    return state
  }
}
