import AppKit
import Testing
@testable import AppCore

@Suite struct MathTests {
  private func isDrawn(_ latex: String) -> Bool { MathRenderer.drawing(latex, size: 16, display: false) != nil }

  /// Formulas that notes and articles really contain. Falling back to source here would be a loss.
  @Test(arguments: [
    #"P(A|B) = \frac{P(A \cap B)}{P(B)}"#, #"f'(x)"#, #"f''(x) + g'^2"#, #"x_1^2 + x_{n-1}"#, #"\sum_{i=1}^{n} x_i"#,
    #"\int_0^\infty e^{-x^2}\,dx"#, #"\mathbb{E}[X]"#, #"\overline{A \cup B}"#, #"X_n \xrightarrow{d} N(0,1)"#,
    #"\begin{cases} 1 & x > 0 \\ 0 & \text{otherwise} \end{cases}"#, #"\begin{bmatrix} 1 & 2 \\ 3 & 4 \end{bmatrix}"#,
    #"\left( \frac{a}{b} \right)^2"#, #"\sqrt[3]{x}"#, #"\hat{p}, \bar{x}, \vec{v}, \widehat{p}"#, #"\text{2nd ace, 50\%}"#,
    #"\lim_{h \to 0}"#, #"\alpha\beta\Gamma"#, #"a \ne b, a \leq b, a \approx b"#, #"A^c, A^{\complement}"#, #"n!"#, #"\binom{n}{k}"#,
    #"x ∈ ℝ"#, #"α + β ≤ ∞"#, #"\operatorname{Var}(X)"#, #"\overrightarrow{AB}"#, #"\cancel{x}"#, #"50\%"#, #"a~b"#,
    #"\begin{aligned} a &= b \\ &= c \end{aligned}"#, #"\max_{\theta} L(\theta)"#, #"\pi*2"#, #"\left\{ x \middle| y \right\}"#, #"|x| < 1"#, #"\|x\|"#,
  ]) func drawsCommonFormulas(_ latex: String) { #expect(isDrawn(latex)) }

  /// Broken, or known to lose or change a symbol.
  @Test(arguments: [
    #"\frac{1}{2"#, #"50%"#, #"x^2^3"#, #"x_"#, #"\foo"#, #"\left( x"#, #"a & b"#, #"\mathcal{x}"#, #"}"#, #"{"#, #"\"#, #""#, #" "#,
    #"\begin{cases} x"#, #"\end{cases}"#, #"\begin{foo}x\end{foo}"#, #"\hat{}"#, #"\color{red}{x}"#, #"\nleqslant"#, "\u{0007}",
  ]) func refusesWhatItCannotDraw(_ latex: String) { #expect(!isDrawn(latex)) }

  @Test func countsEverySymbol() throws {
    let source = try #require(MathSource(#"\frac{a+b}{\sqrt{c}}"#))
    #expect(String(source.symbols.sorted()) == "+abc")
    #expect(source.fractionRules == 1 && source.decorations == 1)
  }

  @Test func refusesHugeAndDeepInput() {
    #expect(!isDrawn(String(repeating: "x", count: 5000)))
    #expect(!isDrawn(String(repeating: "{", count: 500) + "x" + String(repeating: "}", count: 500)))
    #expect(!isDrawn(String(repeating: #"\sqrt"#, count: 500) + "x"))
  }

  /// A long formula is split so it can wrap, without losing width or symbols.
  @Test func splitsLongFormulas() throws {
    let drawing = try #require(MathRenderer.drawing("a + b + c + d + e + f + g + h + i + j = k", size: 16, display: false))
    #expect(drawing.pieces.count > 1)
    let text = RichText.line("$a + b + c + d + e + f + g + h + i + j = k$ end")
    #expect(RichText.plainText(text) == "$a + b + c + d + e + f + g + h + i + j = k$ end")
  }
}

@Suite struct FuzzTests {
  /// Small, fast, and the same on every run, so a failure can be repeated.
  private struct Random: RandomNumberGenerator {
    var state: UInt64
    mutating func next() -> UInt64 {
      state &+= 0x9E37_79B9_7F4A_7C15
      var z = state
      z = (z ^ (z >> 30)) &* 0xBF58_476D_1CE4_E5B9
      z = (z ^ (z >> 27)) &* 0x94D0_49BB_1331_11EB
      return z ^ (z >> 31)
    }
  }
  private static let pieces = [
    "$", "$", "$$", "{", "}", "{", "}", "^", "_", "&", "\\\\", "\\", "'", "*", "**", "#", "- ", " ", " ", "x", "y", "f", "1", "23", "+", "-", "=", "<",
    "(", ")", "[", "]", "|", "~", "%", ",", ".", "é", "α", "∑", "≤", "ℝ", "x̄", "👍🏽", "中", "\u{200B}", "\t", "\n", "\\$", "\\*", "\\{", "\\}", "\\,",
    "\\frac", "\\frac{a}{b}", "\\sqrt", "\\sqrt[3]", "\\text{if }", "\\text", "\\left(", "\\right)", "\\left", "\\right", "\\middle|",
    "\\begin{cases}", "\\end{cases}", "\\begin{matrix}", "\\end{matrix}", "\\begin{array}{cc}", "\\end{array}", "\\begin{", "\\sum", "\\sum_{i}^{n}",
    "\\int", "\\lim", "\\hat", "\\vec{v}", "\\overline", "\\mathbb{R}", "\\mathbb", "\\mathcal", "\\xrightarrow", "\\xrightarrow[a]{b}", "\\underbrace",
    "\\alpha", "\\prime", "\\not", "\\limits", "\\cdot", "\\in", "\\to", "\\substack{a \\\\ b}", "\\binom", "\\operatorname{Var}", "\\boxed", "\\cancel",
    "\\pmod", "\\big", "\\(", "\\)", "\\[", "\\]", "\\displaystyle", "\\quad", "\\foo", "`", "[^pg_a]", "[^", "[[A|b]]", "[[", "==", "<!--", "-->", "%%", "> ",
    "| ", "---", "1. ", "```", "https://a.b", "&amp;",
  ]
  /// `KC_FUZZ=20` runs twenty times as many cases, for after a change to the parser.
  private static let factor = Int(ProcessInfo.processInfo.environment["KC_FUZZ"] ?? "") ?? 1
  private static func text(_ random: inout Random, _ length: ClosedRange<Int>) -> String {
    (0..<Int.random(in: length, using: &random)).map { _ in pieces.randomElement(using: &random)! }.joined()
  }

  /// What may differ: markup that styles, and dashes and bullets that are drawn nicer.
  private func essence(_ text: String) -> String {
    text.filter { !$0.isWhitespace && !"*\\$#-–•\u{200B}\u{2060}\u{202F}".contains($0) }
  }

  @Test(arguments: 0..<8) func pageLinesNeverLoseText(_ seed: Int) {
    var random = Random(state: UInt64(seed))
    for _ in 0..<(1500 * Self.factor) {
      let source = Self.text(&random, 1...14)
      let line = RichText.line(source)
      let shown = RichText.plainText(line)
      #expect(essence(shown) == essence(source), "\(source.debugDescription)")
    }
  }

  /// Only formulas, in balanced dollars, so that far more of them get as far as layout.
  @Test(arguments: 0..<8) func formulasAreDrawnWholeOrNotAtAll(_ seed: Int) {
    var random = Random(state: 1000 + UInt64(seed))
    let math = Self.pieces.filter { !$0.contains("$") && !["`", "[[", "```", "\n"].contains($0) }
    var drawn = 0
    for _ in 0..<(1500 * Self.factor) {
      let latex = (0..<Int.random(in: 1...7, using: &random)).map { _ in math.randomElement(using: &random)! }.joined()
      guard let drawing = MathRenderer.drawing(latex, size: 16, display: Bool.random(using: &random)) else { continue }
      drawn += 1
      for piece in drawing.pieces { #expect(piece.width >= 0 && piece.width < 5000 && piece.ascent + piece.descent > -100, "\(latex)") }
    }
    // Otherwise this would test only the parser's refusals.
    #expect(drawn > 150)
  }

  @Test(arguments: 0..<8) func articlesNeverCrash(_ seed: Int) {
    var random = Random(state: 2000 + UInt64(seed))
    for _ in 0..<(150 * Self.factor) {
      let old = Self.text(&random, 1...60), new = Self.text(&random, 1...60)
      _ = ArticleComposer.compose(new)
      _ = ArticleComposer.compose(new, comparedTo: old)
      _ = RichText.parts(of: new)
    }
  }

  /// A real formula with one character changed is what a vision model's slip looks like.
  @Test func damagedFormulasAreSafe() {
    let formulas = RichTextGallery.lines + RichTextGallery.moreLines
    for formula in formulas {
      for index in formula.indices {
        var damaged = formula
        damaged.remove(at: index)
        #expect(essence(RichText.plainText(RichText.line(damaged))) == essence(damaged), "\(damaged)")
      }
    }
  }
}
