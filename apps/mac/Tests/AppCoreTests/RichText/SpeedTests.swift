import AppKit
import Testing
@testable import AppCore

/// Prints how long pages and articles take. Only a release build says something:
/// `KC_SPEED=1 swift test -c release -Xswiftc -enable-testing --filter SpeedTests`.
@MainActor @Suite(.serialized, .enabled(if: ProcessInfo.processInfo.environment["KC_SPEED"] != nil)) struct SpeedTests {
  /// Sixty different lines, about as much math as a page of handwritten probability notes.
  private static let page = (0..<60).map { index in
    let samples = RichTextGallery.lines
    return samples[index % samples.count] + " and $x_{\(index)}$"
  }
  /// An article of about 5,000 characters with 90 formulas, no two sections alike.
  private static let article = "# Speed\n\n" + (0..<10).map { index in
    RichTextGallery.article.components(separatedBy: "<!-- kc:managed:start id=\"main\" -->")[1]
      .components(separatedBy: "## Sources")[0].replacingOccurrences(of: "P(", with: "P_{\(index)}(")
  }.joined()

  /// Milliseconds, middle and slowest of several runs.
  private func measure(_ name: String, runs: Int = 40, before: () -> Void = {}, _ body: () -> Void) -> Double {
    var times: [Double] = []
    for _ in 0..<runs {
      before()
      let start = ContinuousClock.now
      autoreleasepool { body() }
      let time = ContinuousClock.now - start
      times.append(Double(time.components.attoseconds) / 1e15 + Double(time.components.seconds) * 1000)
    }
    times.sort()
    print(String(format: "SPEED %@: median %.2f ms, slowest %.2f ms (%d runs)", name, times[runs / 2], times[runs - 1], runs))
    return times[runs / 2]
  }

  /// Text, layout, and one screen of drawing, which is everything before the article is visible.
  private func open(_ markdown: String) {
    let coordinator = ArticleText.Coordinator()
    let scroll = NSScrollView(frame: NSRect(x: 0, y: 0, width: 900, height: 760))
    scroll.documentView = coordinator.view
    coordinator.view.setFrameSize(NSSize(width: 900, height: 760))
    coordinator.show(ArticleComposer.compose(markdown))
    coordinator.view.layoutManager!.ensureLayout(for: coordinator.view.textContainer!)
    let visible = NSRect(x: 0, y: 0, width: 900, height: 760)
    let bitmap = NSBitmapImageRep(
      bitmapDataPlanes: nil, pixelsWide: 1800, pixelsHigh: 1520, bitsPerSample: 8, samplesPerPixel: 4, hasAlpha: true, isPlanar: false,
      colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
    bitmap.size = visible.size
    coordinator.view.cacheDisplay(in: visible, to: bitmap)
  }

  @Test func pagesAndArticles() {
    open("Warm up the $f$ont.")
    let lines = Self.page
    _ = measure("60-line page, first time", runs: 15, before: MathRenderer.emptyCache) { lines.forEach { _ = RichText.line($0) } }
    let warm = measure("60-line page, warm") { lines.forEach { _ = RichText.line($0) } }
    let short = measure("gallery article, first open", runs: 15, before: MathRenderer.emptyCache) { open(RichTextGallery.article) }
    print("SPEED typical article: \(Self.article.count) characters")
    let first = measure("typical article, first open", runs: 15, before: MathRenderer.emptyCache) { open(Self.article) }
    _ = measure("typical article, opened again") { open(Self.article) }
    _ = measure("typical article, compose only") { _ = ArticleComposer.compose(Self.article) }
    #expect(warm < 8)
    #expect(short < 50 && first < 50)
  }
}
