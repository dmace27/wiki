import AppKit
import Testing
@testable import AppCore

@MainActor @Suite struct NoteReviewTests {
  let app = AppModel(project: URL(fileURLWithPath: "/demo/\(UUID())"), isDemo: true, transport: { DemoTransport(.normal, step: 0) })
  let root = FileManager.default.temporaryDirectory.appendingPathComponent("kc-draft-tests-\(UUID())")
  let note = "nt_prob8"

  private func opened(_ note: String? = nil) async -> NoteReview {
    let review = NoteReview(app: app, noteID: note ?? self.note, draftRoot: root)
    await review.reload()
    return review
  }
  private func number(_ review: NoteReview) -> Int? { review.page?.pageNumber }
  private func files() -> [String] {
    (FileManager.default.enumerator(atPath: root.path)?.allObjects as? [String] ?? []).filter { $0.hasSuffix(".json") }
  }

  @Test func opensWhereTheUserIsNeededAndMovesOnInOrder() async {
    let review = await opened()
    review.open(5)
    // 1 to 5 are checked and 7 is blank.
    #expect(number(review) == 6 && review.needsUser(review.page!))
    let save = review.confirm()
    #expect(number(review) == 8)  // before the save is back
    #expect(review.saving == [6])
    await save?.value
    #expect(review.pages[5].state == .checked && review.saving.isEmpty)
    review.confirm()
    #expect(number(review) == 9 && review.page?.state == .failed)
  }

  @Test func theOrderWrapsToSkippedPagesAndThenEnds() async {
    let review = await opened()
    review.open(13)
    var seen: [Int] = [], saves: [Task<Void, Never>?] = []
    while !review.allChecked { seen.append(number(review)!); saves.append(review.confirm()) }
    #expect(seen == [14, 6, 8, 9, 10, 11, 12, 13])
    for save in saves { await save?.value }
    #expect(review.allChecked && review.hasCheckedPages)
    #expect(app.note(note)?.needsYou == 0)
  }

  @Test func savingSendsTheTypedText() async throws {
    let review = await opened()
    review.open(5)
    review.edit!.replace(0...0, with: ["Mine"], step: .other)
    #expect(review.unsaved == [6])
    await review.confirm()?.value
    #expect(try await app.engine.pages(of: note).pages[5].text.hasPrefix("Mine\n"))
    #expect(review.unsaved.isEmpty && !review.edit(for: review.pages[5]).isEdited)
  }

  @Test func draftsSurviveARestartAndGoOnceSaved() async {
    let first = await opened()
    first.open(5)
    first.edit!.replace(0...0, with: ["Extra", "Mine"], step: .other)
    first.keepDrafts()
    #expect(files().count == 1)

    let second = await opened()
    #expect(second.unsaved == [6])
    let edit = second.edit(for: second.pages[5])
    #expect(edit.text.string.hasPrefix("Extra\nMine\n") && edit.offer == nil)
    #expect(edit.text.flags.map(\.line) == [6])  // was line 5
    second.open(5)
    await second.confirm()?.value
    _ = await opened()  // waits for the draft queue
    second.keepDrafts()
    try? await Task.sleep(for: .milliseconds(100))
    #expect(files().isEmpty)
  }

  @Test func lateConfirmationCannotEraseANewerVisit() async throws {
    let first = await opened()
    let second = await opened()
    first.open(5)
    second.open(5)
    first.edit!.replace(0...0, with: ["Submitted"], step: .other)
    let save = try #require(first.confirm())
    // The save task cannot resume on the main actor until we yield.
    second.edit!.replace(0...0, with: ["Newer"], step: .other)
    second.keepDrafts()
    await save.value
    first.keepDrafts()
    let reopened = await opened()
    #expect(reopened.edit(for: reopened.pages[5]).text.lines.first?.text == "Newer")
  }

  @Test func turningThePageWritesTheDraft() async {
    let review = await opened()
    review.open(5)
    review.edit!.replace(0...0, with: ["Mine"], step: .other)
    review.step(1)
    #expect(files().count == 1)
    review.step(-1)
    #expect(review.edit!.text.lines[0].text == "Mine")
  }

  @Test func undoingEverythingDropsTheDraft() async {
    let review = await opened()
    review.open(5)
    review.edit!.replace(0...0, with: ["Mine"], step: .other)
    review.keepDrafts()
    review.edit!.undo()
    review.keepDrafts()
    #expect(files().isEmpty && review.unsaved.isEmpty)
  }

  @Test func aStaleSaveKeepsTheTextAndShowsTheNewPage() async throws {
    let review = await opened()
    review.open(5)
    review.edit!.replace(0...0, with: ["Mine"], step: .other)
    _ = try await app.engine.save(review.page!, of: note, text: "Changed elsewhere")
    await review.confirm()?.value
    let page = review.pages[5], edit = review.edit(for: page)
    #expect(page.text == "Changed elsewhere")
    #expect(edit.text.string.hasPrefix("Mine\n") && edit.offer?.text.string == "Changed elsewhere")
    #expect(review.needsUser(page) && app.toast != nil)

    // The same is true after a restart.
    review.keepDrafts()
    let again = await opened()
    let restored = again.edit(for: again.pages[5])
    #expect(restored.text.string.hasPrefix("Mine\n") && restored.offer?.reason == .pageChanged)

    // Saving again, on top of the new page, works.
    review.open(5)
    await review.confirm()?.value
    #expect(review.pages[5].text.hasPrefix("Mine\n") && review.unsaved.isEmpty)
  }

  @Test func aStaleUntouchedPageShowsTheNewText() async throws {
    let review = await opened()
    review.open(5)
    _ = try await app.engine.save(review.page!, of: note, text: "Changed elsewhere")
    await review.confirm()?.value
    #expect(review.edit(for: review.pages[5]).text.string == "Changed elsewhere")
  }

  @Test func typingDuringASaveIsKept() async {
    let review = await opened()
    review.open(5)
    let save = review.confirm()
    review.open(5)
    review.edit!.replace(0...0, with: ["Later"], step: .other)
    await save?.value
    #expect(review.edit!.text.lines[0].text == "Later" && review.needsUser(review.page!))
  }

  @Test func transcriptionsArriveAroundTheUsersTyping() async throws {
    for try await _ in app.engine.read("nt_new") {}
    let review = await opened("nt_new")
    #expect(review.pages.count == 6 && review.page?.suggestion == nil)
    review.edit!.replace(0...0, with: ["Mine"], step: .other)
    for try await _ in app.engine.suggest("nt_new") {}
    await review.reload()
    #expect(review.edit!.text.lines[0].text == "Mine" && review.edit!.offer?.reason == .betterTranscription)
    #expect(review.edit(for: review.pages[1]).text.string.contains("$"))
  }

  @Test func draftsCountOnceAndAreDiscoveredBeforeOpeningPages() async {
    let review = await opened()
    review.open(0)
    review.edit!.replace(0...0, with: ["Checked draft"], step: .other)
    review.open(5)
    review.edit!.replace(0...0, with: ["Unchecked draft"], step: .other)
    review.keepDrafts()
    #expect(review.additionalChecks == 1)

    let reopened = NoteReview(app: app, noteID: note, draftRoot: root)
    reopened.discoverDrafts()
    #expect(reopened.unsaved == [1, 6])
    await reopened.reload()
    #expect(reopened.additionalChecks == 1)
  }

  @Test func typedNotesAskForNothing() async {
    let review = await opened("nt_stats")
    #expect(review.allChecked && !review.hasCheckedPages && review.nextNeedingUser == nil)
  }

  @Test func imagesAreDecodedSmallAndCancelled() async throws {
    let review = await opened(), path = try #require(review.page?.imagePath), images = PageImages()
    let image = try #require(await images.load(path, maxPixel: 256))
    #expect(max(image.width, image.height) == 256)
    #expect(images.cached(path, maxPixel: 256) != nil)
    let cancelled = Task { () -> CGImage? in
      withUnsafeCurrentTask { $0?.cancel() }
      return await images.load(path, maxPixel: 512)
    }
    #expect(await cancelled.value == nil)
    #expect(await images.load("/missing.png", maxPixel: 256) == nil)
  }
}
