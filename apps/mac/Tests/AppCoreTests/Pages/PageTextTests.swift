import Foundation
import Testing
@testable import AppCore

private func flag(_ line: Int) -> Page.Flag { .init(line: line, reasons: ["why \(line)"], readAs: ["was \(line)"]) }
private func doubtful(_ text: PageText) -> [String] { text.lines.filter { $0.doubt != nil }.map(\.text) }

@Suite struct PageTextTests {
  @Test(arguments: ["", "a", "a\nb\n", "\n\na", "a\n\n"]) func textSurvivesUnchanged(_ text: String) {
    #expect(PageText(text).string == text)
  }

  @Test func onlyLineFeedsAdvanceDoubtNumbers() {
    let text = PageText("a\r\nb\rc\u{2028}d\u{85}\u{0C}\nlast\r", flags: [flag(3)])
    #expect(text.lines.count == 3)
    #expect(doubtful(text) == ["last"])
  }

  @Test func doubtsFollowTheirLineWhenLinesChangeAbove() {
    var text = PageText("a\nb\nc", flags: [flag(3)])
    text.replace(0...0, with: ["a", "new", "newer"])
    #expect(doubtful(text) == ["c"])
    #expect(text.flags.map(\.line) == [5])
    text.replace(0...3, with: ["b"])
    #expect(text.flags == [.init(line: 2, reasons: ["why 3"], readAs: ["was 3"])])
  }

  @Test func returnAtTheStartPushesTheDoubtDown() {
    var text = PageText("a\nb", flags: [flag(2)])
    text.replace(1...1, with: ["", "b"])
    #expect(text.flags.map(\.line) == [3])
  }

  @Test func splittingKeepsAndJoiningGathersDoubts() {
    var text = PageText("one two\nthree", flags: [flag(1), flag(2)])
    text.replace(0...0, with: ["one", " two"])
    #expect(doubtful(text) == ["one", "three"])
    let caret = text.replace(TextSpan(.init(line: 1, offset: 4), .init(line: 2, offset: 0)), with: "")
    #expect(caret == .init(line: 1, offset: 4))
    #expect(text.string == "one\n twothree")
    #expect(text.lines[1].doubt?.reasons == ["why 2"])
  }

  @Test func deletingALineTakesItsDoubtWithIt() {
    var text = PageText("a\nb\nc", flags: [flag(2)])
    text.replace(0...2, with: ["a", "c"])
    #expect(text.flags.isEmpty)
  }

  @Test func nextDoubtWrapsAround() {
    let text = PageText("a\nb\nc\nd", flags: [flag(2), flag(4)])
    #expect(text.nextDoubt(after: nil) == 1)
    #expect(text.nextDoubt(after: 1) == 3)
    #expect(text.nextDoubt(after: 3) == 1)
    #expect(PageText("a").nextDoubt(after: nil) == nil)
  }

  @Test func clicksOnDrawnTextLandInTheSource() {
    let source = "so $x^2$ is **big** and $y$", drawn = "so \u{FFFC} is big and \u{FFFC}"
    func at(_ offset: Int) -> Int { sourceOffset(ofDrawn: offset, in: drawn, source: source) }
    #expect(at(0) == 0)
    #expect(at(3) == 3)  // before the formula
    #expect(at(4) == 8)  // after it
    #expect((source as NSString).substring(from: at(9)) == "ig** and $y$")
    #expect(at((drawn as NSString).length) == source.count)
    #expect(sourceOffset(ofDrawn: 99, in: "", source: "") == 0)
    // A formula drawn in three pieces, so that it can wrap.
    let pieces = "a \u{FFFC}\u{FFFC}\u{FFFC} b", long = "a $x+y+z$ b"
    #expect((2...6).map { sourceOffset(ofDrawn: $0, in: pieces, source: long) } == [2, 4, 6, 9, 10])
  }
}

@MainActor @Suite struct PageEditTests {
  private func page(_ text: String, suggestion: String? = nil, sha: String = "1", state: PageState = .toCheck) -> Page {
    Page(pageId: "p", pageNumber: 1, imagePath: nil, text: text, textSha256: sha, state: state,
         suggestion: suggestion.map { .init(text: $0, wholePageUnchecked: false, flags: []) })
  }

  @Test func typingUndoesTogetherAndOtherEditsAlone() {
    let edit = PageEdit(page("a\nb")), now = Date()
    edit.replace(0...0, with: ["ax"], step: .typing(line: 0), now: now)
    edit.replace(0...0, with: ["axy"], step: .typing(line: 0), now: now + 0.2)
    edit.replace(1...1, with: ["bz"], step: .typing(line: 1), now: now + 0.4)
    edit.undo()
    #expect(edit.text.string == "axy\nb")
    edit.undo()
    #expect(edit.text.string == "a\nb" && !edit.isEdited)
    edit.redo(); edit.redo()
    #expect(edit.text.string == "axy\nbz")
  }

  @Test func offscreenTextFollowsATranscription() {
    let edit = PageEdit(page("rough"))
    edit.receive(page("rough", suggestion: "better"), isOpen: false)
    #expect(edit.text.string == "better" && !edit.isEdited && edit.offer == nil)
  }

  @Test func openTextWaitsForExplicitAcceptance() {
    let edit = PageEdit(page("rough"))
    edit.receive(page("rough", suggestion: "better"))
    #expect(edit.text.string == "rough")
    edit.selection = TextSpan(caret: .init(line: 0, offset: 2))
    edit.selection = nil
    #expect(edit.text.string == "rough" && edit.offer?.reason == .betterTranscription)
    edit.takeOffer()
    #expect(edit.text.string == "better" && edit.offer == nil)
  }

  @Test func typedTextStaysAndTheNewTextIsOffered() {
    let edit = PageEdit(page("rough"))
    edit.replace(0...0, with: ["mine"], step: .other)
    edit.receive(page("rough", suggestion: "better"))
    #expect(edit.text.string == "mine" && edit.offer?.reason == .betterTranscription)
    edit.receive(page("other", sha: "2"))
    #expect(edit.text.string == "mine" && edit.offer?.reason == .pageChanged && edit.isEdited)
    edit.takeOffer()
    #expect(edit.text.string == "other" && !edit.isEdited)
    edit.undo()
    #expect(edit.text.string == "mine" && edit.isEdited)
  }

  @Test func checkedPagesShowTheirSavedText() {
    #expect(page("saved", suggestion: "old", state: .checked).startingText.string == "saved")
  }
}
