import AppKit
import Testing
@testable import AppCore

@Suite struct ArticleTextTests {
  private func shown(_ markdown: String, before: String? = nil, showsTitle: Bool = true) -> String {
    RichText.plainText(ArticleComposer.compose(markdown, comparedTo: before, showsTitle: showsTitle).text)
  }

  @Test func comparisonsExposeHiddenTitlesAndIdenticallyLabelledLinks() {
    let old = "# Original\n\n[Notes](old.pdf)"
    let new = "# Revised\n\n[Notes](new.pdf)"
    let comparison = shown(new, before: old, showsTitle: false)
    for value in ["Original", "Revised", "old.pdf", "new.pdf"] {
      #expect(comparison.contains(value))
    }
  }

  @Test func revealsChangesOutsideTheWords() {
    for (before, after) in [("- [ ] Read", "- [x] Read"), ("## Read\n\nBody", "### Read\n\nBody"), ("1. Read", "2. Read")] {
      let diff = ArticleDiff(from: MarkdownDocument(before).blocks, to: MarkdownDocument(after).blocks)
      #expect(diff.parts.contains { $0.change == .removed })
      #expect(diff.parts.contains { $0.change == .added })
    }
    let old = "---\ntag: old\n---\nBody <!-- original -->"
    let new = "---\ntag: new\n---\nBody <!-- updated -->"
    let comparison = shown(new, before: old)
    for value in ["tag: old", "tag: new", "original", "updated"] { #expect(comparison.contains(value)) }
    #expect(!shown(new).contains("updated"))
  }

  @Test func showsOnlyWhatIsForReading() {
    let text = shown(RichTextGallery.article)
    #expect(text.hasPrefix("Conditional probability\nDefinition\n$P(A|B)$ is the chance"))
    #expect(text.components(separatedBy: "Conditional probability").count == 2)
    for hidden in ["kc_schema", "kc:managed", "Sources", "demo.pdf", "pg_one", "[["] { #expect(!text.contains(hidden)) }
    #expect(text.contains("Related concepts\n• Independence"))
    #expect(!shown(RichTextGallery.article, showsTitle: false).contains("Conditional probability"))
  }

  @Test func leavesOutEmptyRelatedConcepts() {
    #expect(shown("# A\n\nText.\n\n## Related concepts\n\n## Sources\n\n[^pg_a]: [x](y)\n") == "A\nText.")
  }

  @Test func titleComesFromFrontmatterWhenThereIsNoHeading() {
    #expect(shown("---\ntitle: \"Bayes \\\"rule\\\"\"\n---\n\nText.") == "Bayes \"rule\"\nText.")
  }

  @Test func numbersCitationsByFirstAppearance() {
    let markdown = "One [^pg_b] [^pg_a]. Two [^pg_b].\n\n- Three [^pg_c]\n\n[^pg_a]: x\n[^pg_b]: y"
    #expect(RichText.citations(in: markdown) == ["pg_b", "pg_a", "pg_c"])
    #expect(shown(markdown) == "One [1] [2]. Two [1].\n• Three [3]")
  }

  @Test func readsWhatTheWriterEscapes() {
    #expect(shown(##"\*not bold\* \[\[no\]\] 5 \< 6 \%% \<!-- a \# \$5 \\ b"##) == #"*not bold* [[no]] 5 < 6 %% <!-- a # $5 \ b"#)
  }

  @Test(.timeLimit(.minutes(1)), arguments: ["\t> quote", "\u{A0}> quote", "\u{2003}> quote", "- a\n\t> quote"])
  func quotesAfterUnusualSpaceDoNotHang(_ markdown: String) { #expect(shown(markdown).hasSuffix("quote")) }

  @Test func codeKeepsCommentsAndMarkup() {
    #expect(shown("```\n<!-- a --> **b** [^x]: y\n```") == "<!-- a --> **b** [^x]: y")
    #expect(shown("Use `**a**` here") == "Use **a** here")
  }

  @Test func listsKeepTheirNumbersAndNesting() {
    let blocks = MarkdownDocument("1. a\n2. b\n   - c\n     more\n3. d\n\ntext").blocks
    #expect(blocks.map(\.indent) == [0, 0, 1, 0, 0])
    #expect(shown("1. a\n2. b\n   - c\n3. d") == "1. a\n2. b\n• c\n3. d")
  }

  @Test func wikiLinksCarryTheTitleNotTheAlias() {
    let text = ArticleComposer.compose("See [[Bayes' rule|the rule]] and [[Law]].").text
    var titles: [String] = []
    text.enumerateAttribute(.link, in: text.wholeRange) { value, _, _ in
      if case Inline.Link.article(let title)? = value { titles.append(title) }
    }
    #expect(titles == ["Bayes' rule", "Law"])
    #expect(text.string == "See the rule and Law.")
  }

  @Test func onlyWebAddressesOpen() {
    #expect(InlineParser.parse("[a](file:///etc/passwd) [b](javascript:x) [c](https://a.b)", .article).compactMap(\.link).count == 1)
  }

  @Test func changesKeepBothVersions() {
    let parts = ArticleDiff(from: MarkdownDocument("The old cat sat here.\n\nGone.").blocks, to: MarkdownDocument("The new cat sat here.\n\nAdded text.").blocks).parts
    #expect(parts.map(\.change) == [.same, .removed, .added])
    let words = parts[0].runs.map { ($0.change, $0.inlines.map(\.words).joined()) }
    #expect(words.contains { $0 == (.removed, "old") } && words.contains { $0 == (.added, "new") })
    // Without the removed runs, exactly the new text is left.
    #expect(words.filter { $0.0 != .removed }.map(\.1).joined().replacingOccurrences(of: "\u{202F}", with: " ").split(separator: " ").joined(separator: " ") == "The new cat sat here.")
  }

  @Test func anUnchangedArticleShowsNoChange() {
    #expect(ArticleDiff(from: MarkdownDocument(RichTextGallery.article).blocks, to: MarkdownDocument(RichTextGallery.article).blocks).parts.allSatisfy { !$0.isChanged })
  }

  @Test func groupsFormulasThatSpanLines() {
    #expect(RichText.parts(of: "a\n$$\nx\n$$\nb").map(\.lines) == [0..<1, 1..<4, 4..<5])
    #expect(RichText.parts(of: "a $$ b\n\nc").map(\.lines) == [0..<1, 1..<2, 2..<3])
  }
}

/// The real view in an off-screen window, driven by real events.
@MainActor @Suite(.serialized) struct ArticleViewTests {
  let view = ArticleTextView.make()
  let window: NSWindow
  let coordinator: ArticleText.Coordinator

  init() {
    window = NSWindow(contentRect: NSRect(x: -5000, y: 0, width: 900, height: 300), styleMask: [.borderless], backing: .buffered, defer: false)
    window.isReleasedWhenClosed = false
    coordinator = ArticleText.Coordinator()
    let scroll = NSScrollView(frame: NSRect(x: 0, y: 0, width: 900, height: 300))
    scroll.documentView = coordinator.view
    coordinator.view.frame.size.width = 900
    window.contentView = scroll
  }
  private var text: ArticleTextView { coordinator.view }
  private func show(_ markdown: String) { coordinator.show(ArticleComposer.compose(markdown)); window.layoutIfNeeded() }
  private func press(_ code: UInt16, _ characters: String, _ flags: NSEvent.ModifierFlags = []) {
    text.keyDown(with: NSEvent.keyEvent(
      with: .keyDown, location: .zero, modifierFlags: flags, timestamp: 0, windowNumber: window.windowNumber, context: nil,
      characters: characters, charactersIgnoringModifiers: characters, isARepeat: false, keyCode: code)!)
  }

  @Test func copiesFormulasAsSource() {
    show(RichTextGallery.article)
    text.selectAll(nil)
    let board = NSPasteboard(name: .init("kc-tests-\(UUID())"))
    board.declareTypes([.string], owner: nil)
    #expect(text.writeSelection(to: board, type: .string))
    let copied = board.string(forType: .string) ?? ""
    #expect(copied.contains(#"$P(A|B) = \frac{P(A \cap B)}{P(B)}$, as long as $P(B) > 0$."#))
    #expect(!copied.contains("\u{FFFC}"))
    board.releaseGlobally()
  }

  @Test func returnOpensTheLinkTabReached() {
    var links: [String] = [], pages: [String] = []
    coordinator.onLink = { links.append($0) }
    coordinator.onCitation = { pages.append($0) }
    show("See [[Bayes|it]]. [^pg_a]")
    window.makeFirstResponder(text)
    press(48, "\t"); press(36, "\r")
    press(48, "\t"); press(36, "\r")
    #expect(links == ["Bayes"] && pages == ["pg_a"])
    press(48, "\u{19}", .shift); press(36, "\r")
    #expect(links == ["Bayes", "Bayes"])
  }

  @Test func missingArticlesAreNotLinks() {
    show("[[Here]] and [[Missing]]")
    text.updateLinks { $0 == "Here" }
    let storage = text.textStorage!
    #expect(storage.attribute(.link, at: 0, effectiveRange: nil) != nil)
    #expect(storage.attribute(.link, at: storage.length - 1, effectiveRange: nil) == nil)
    text.updateLinks { _ in true }
    #expect(storage.attribute(.link, at: storage.length - 1, effectiveRange: nil) != nil)
  }

  @Test func selectingACitationScrollsOnlyWhenNeeded() {
    let filler = String(repeating: "Some words to fill the page.\n\n", count: 40)
    show("Top. [^pg_a]\n\n" + filler + "End. [^pg_b]")
    let responder = window.firstResponder
    text.select(citation: "pg_a")
    #expect(text.visibleRect.minY == 0)
    text.select(citation: "pg_b")
    #expect(text.visibleRect.minY > 500)
    #expect(window.firstResponder === responder)
  }

  @Test func columnStaysReadable() {
    show(RichTextGallery.article)
    #expect(text.textContainer!.size.width == ArticleComposer.measure)
    text.leading = Theme.xl
    #expect(text.textContainerOrigin.x == Theme.xl)
    text.setFrameSize(NSSize(width: 300, height: 300))
    #expect(text.textContainer!.size.width == 300 - 2 * Theme.xl)
  }

  /// Switching the appearance redraws the same formula in the new color.
  @Test func mathFollowsTheAppearance() throws {
    show("$$\\sum M$$")
    func brightness(_ name: NSAppearance.Name) throws -> CGFloat {
      window.appearance = NSAppearance(named: name)
      window.layoutIfNeeded()
      let bitmap = try #require(text.bitmapImageRepForCachingDisplay(in: text.bounds))
      text.cacheDisplay(in: text.bounds, to: bitmap)
      var ink: [CGFloat] = []
      for x in stride(from: 0, to: bitmap.pixelsWide, by: 1) {
        for y in stride(from: 0, to: min(bitmap.pixelsHigh, 300), by: 1) {
          if let color = bitmap.colorAt(x: x, y: y)?.usingColorSpace(.sRGB), color.alphaComponent > 0.95 { ink.append(color.brightnessComponent) }
        }
      }
      try #require(ink.count > 20)
      return ink.reduce(0, +) / CGFloat(ink.count)
    }
    #expect(try brightness(.aqua) < 0.3)
    #expect(try brightness(.darkAqua) > 0.8)
    #expect(try brightness(.aqua) < 0.3)
  }

  @Test func voiceOverHearsFormulas() {
    show("Let $x^2$ be. [^pg_a]")
    #expect(text.accessibilityValue() == "Let x^2 be. [1]")
  }
}
