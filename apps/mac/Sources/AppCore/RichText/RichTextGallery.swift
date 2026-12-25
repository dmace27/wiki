import SwiftMath
import SwiftUI

/// Samples of every kind of text and math, to look at closely:
/// `./snap.sh out.png --screen gallery:article --appearance dark`.
struct RichTextGallery: View {
  let page: String
  var body: some View {
    Group {
      switch page {
      case "article": ArticleText(markdown: Self.article, selectedCitation: "pg_two")
      case "markdown": ArticleText(markdown: Self.markdown)
      case "tall": ArticleText(markdown: Self.tall)
      case "diff": ArticleText(markdown: Self.article, comparedTo: Self.earlier)
      case "broken": lines(Self.broken)
      case "more": lines(Self.moreLines)
      case "latin", "fira": fonts
      default: lines(Self.lines)
      }
    }
    .frame(maxWidth: .infinity, maxHeight: .infinity)
    .background(Color.theme(Theme.surface))
    .ignoresSafeArea()
  }

  private func lines(_ samples: [String]) -> some View {
    VStack(alignment: .leading, spacing: Theme.sm) {
      ForEach(samples, id: \.self) { RichLine(source: $0) }
    }
    .padding(Theme.xxl)
    .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
  }

  private var fonts: some View {
    MathRenderer.font = page == "latin" ? .latinModernFont : .firaFont
    return ArticleText(markdown: Self.article)
  }

  static let lines = [
    #"# Conditional probability"#,
    #"$P(A|B) = \frac{P(A \cap B)}{P(B)}$, as long as $P(B) > 0$"#,
    #"$P(\text{2nd ace} \mid \text{1st ace}) = \frac{3}{51}$"#,
    #"$$P(A) = \sum_{i=1}^{n} P(A|B_i)\,P(B_i)$$"#,
    #"- so *independent* means **knowing B** tells us nothing"#,
    #"$f'(x) = \lim_{h \to 0} \frac{f(x+h) - f(x)}{h}$ and $f''(x)$, $g'^2$"#,
    #"$f(x) = \begin{cases} x^2 & \text{if } x \geq 0 \\ -x & \text{otherwise} \end{cases}$"#,
    #"$A = \begin{bmatrix} 1 & 2 \\ 3 & 4 \end{bmatrix}$, $\det A = \left| \begin{array}{cc} a & b \\ c & d \end{array} \right| = ad - bc$"#,
    #"$\mathbb{E}[X^2] - \mathbb{E}[X]^2$, $\overline{A \cup B} = \overline{A} \cap \overline{B}$, $\bar{x}$, $\hat{\theta}$, $\vec{v}$"#,
    #"$X_n \xrightarrow{d} \mathcal{N}(0, \sigma^2)$ as $n \to \infty$"#,
    #"$\int_0^\infty e^{-x^2}\,dx = \frac{\sqrt{\pi}}{2}$"#,
    #"$\alpha\beta\gamma\delta\epsilon\varepsilon\theta\lambda\mu\pi\rho\sigma\phi\varphi\omega\ \Gamma\Delta\Theta\Lambda\Sigma\Phi\Psi\Omega$"#,
    #"P(A ∩ B) ≤ P(A), x ∈ ℝ, α ≠ β, ∑ xᵢ → ∞"#,
  ]
  static let moreLines = [
    #"Math beside words: xH $xH$ 0123 $0123$ (a) $(a)$ p $p$ gy $gy$ = $=$"#,
    #"$\underbrace{a + b + c}_{n \text{ terms}}$, $\boxed{x = 3}$, $\cancel{x}$, $\sqrt[3]{x + \sqrt{y}}$, $\binom{n}{k}$"#,
    #"$\left( \frac{1}{1 + \frac{1}{x}} \right)^2 \left\{ x \middle| y \right\}$, $\bigl( \Bigl( \biggl( x$"#,
    #"$\begin{pmatrix} 1 & 2 \\ 3 & 4 \end{pmatrix}^T$, $\overline{A}^c$, $(a+b)^2$, ${x}^2$, $\left(x\right)^2_1$, $\left[ \frac{x^3}{3} \right]_0^1$"#,
    #"$\widehat{ABC}$, $\overrightarrow{AB}$, $\widetilde{xyz}$, $\dot{x}$, $\ddot{x}$, $\mathfrak{g}$, $\mathcal{L}$, $\mathbf{x}$, $\bm{\beta}$, $\mathbb{1}_A$"#,
    #"$\begin{aligned} a &= b + c \\ &= d - e \\ &= \frac{f}{g} \end{aligned}$"#,
    #"$\sum_{\substack{i=1 \\ i \neq j}}^{n} a_i$, $\prod_{k} x_k$, $\max_{\theta} L(\theta)$, $\operatorname{Var}(X)$, $\arg\max_x f(x)$"#,
    #"$\text{well-known: if $x > 0$, don't (50\%)}$, $50%$ and $x \not\in A$, $a \equiv b \pmod{n}$"#,
    #"$\iint_D f\,dA = \oint_C \mathbf{F} \cdot d\mathbf{r}$, $\frac{\partial f}{\partial x}$, $\nabla \times \mathbf{F}$"#,
    #"$P(X_1 = x_1, X_2 = x_2, \dots, X_n = x_n) = P(X_1 = x_1)\,P(X_2 = x_2 \mid X_1 = x_1) \cdots P(X_n = x_n \mid X_1 = x_1, \dots, X_{n-1} = x_{n-1})$ is the chain rule, which wraps"#,
  ]
  /// What a vision model gets wrong. Every character must still be on screen.
  static let broken = [
    #"$\frac{1}{2$ is missing a brace"#,
    #"$P(A|B = \frac{1}{3} and then no closing dollar"#,
    #"Unknown: $x \foo y$ but $x + y$ is fine"#,
    #"No dollars: \frac{a}{b} and \alpha_1 are source, so is \begin{cases} x \\ y \end{cases}"#,
    #"Costs $5 and $10, or \$3; a*b*c and 2 * 3 * 4 stay"#,
    #"$x^2^3$, $x_$, $\left( x$, $a & b$, $\mathcal{x}$"#,
    #"\( x^2 \) and \[ y = \frac{1}{x} \] are math too"#,
    #"$$"#,
    #"- $-3x = 6$ keeps its dash"#,
    #"$ x + y = 3 $ has loose dollars"#,
  ]

  static let earlier = #"""
    # Conditional probability

    <!-- kc:managed:start id="main" -->

    ## Definition

    $P(A|B)$ is the chance of $A$ once $B$ has happened: $P(A|B) = \frac{P(A \cap B)}{P(B)}$. The sample space shrinks to $B$. [^pg_one]

    This follows from the axioms in one step, which we skip here. [^pg_one]

    ## Example

    - Draw two cards **without** replacement.
    - If the first is an ace, $P(\text{2nd ace}) = \frac{4}{52}$. [^pg_one]
    - The deck is now smaller.

    ## Sources

    [^pg_one]: [Probability week 8.pdf, p. 1](_sources/demo.pdf#page=1)
    """#
  static let article = #"""
    ---
    kc_schema: 1
    title: "Conditional probability"
    ---

    # Conditional probability

    <!-- kc:managed:start id="main" -->

    ## Definition

    $P(A|B)$ is the chance of $A$ once $B$ is known to have happened: $P(A|B) = \frac{P(A \cap B)}{P(B)}$, as long as $P(B) > 0$. The sample space shrinks to $B$, and the chances are rescaled. [^pg_one] [^pg_two]

    ## Example

    - Draw two cards **without** replacement.
    - If the first is an ace, $P(\text{2nd ace} \mid \text{1st ace}) = \frac{3}{51}$. [^pg_one]
    - The deck is now smaller, so *every* later chance changes.

    ## Turning it around

    [[Bayes' rule]] swaps the two events: $P(B|A) = \frac{P(A|B)\,P(B)}{P(A)}$. When $P(A)$ is unknown, expand it with the [[Law of total probability|law of total probability]], $P(A) = \sum_{i=1}^{n} P(A|B_i)\,P(B_i)$. [^pg_two]

    ## Related concepts

    - [[Independence]] — then $P(A|B) = P(A)$, so nothing changes. [^pg_three]

    ## Sources

    [^pg_one]: [Probability week 8.pdf, p. 1](_sources/demo.pdf#page=1)
    [^pg_two]: [Probability week 8.pdf, p. 2](_sources/demo.pdf#page=2)
    [^pg_three]: [Probability week 8.pdf, p. 4](_sources/demo.pdf#page=4)

    <!-- kc:managed:end -->
    """#
  static let markdown = #"""
    # Everything else

    A paragraph with **bold**, *italic*, ***both***, ~~struck~~, ==marked==, `code()`, a [web link](https://example.com), \*escaped\*, and a footnote.[^why]

    ### A smaller heading

    1. First
    2. Second
       - Nested, with a line long enough that it has to wrap around to show where the second line starts
       - Again
    3. Third

    - [x] Done
    - [ ] Not done

    > A quote with $x^2$ in it.
    >
    > > And one inside.

    ```
    def f(x):
        return x * 2
    ```

    | Event | Chance | Note |
    | --- | --- | --- |
    | $A$ | $\frac{1}{2}$ | heads |
    | $B$ | 0.25 | two heads |

    ---

    After the rule.

    [^why]: Because someone asked.
    """#
  static let tall = #"""
    # Tall math

    The variance is the average squared distance from the mean, $\operatorname{Var}(X) = \mathbb{E}[(X - \mu)^2]$, and it equals $\frac{\sum_{i=1}^{n} (x_i - \bar{x})^2}{n - 1}$ for a sample, where the line above holds $g$, $y$, and $p$ and the next line after has $\frac{1}{1 + \frac{1}{x}}$ and tall letters.

    $$\int_{-\infty}^{\infty} \frac{1}{\sigma\sqrt{2\pi}} e^{-\frac{(x-\mu)^2}{2\sigma^2}}\,dx = 1$$

    Text after a display formula. The next one wraps:

    $$P(X_1 = x_1, \dots, X_n = x_n) = P(X_1 = x_1)\,P(X_2 = x_2 \mid X_1 = x_1) \cdots P(X_n = x_n \mid X_1 = x_1, \dots, X_{n-1} = x_{n-1})$$

    $$M = \begin{pmatrix} a_{11} & a_{12} & \cdots & a_{1n} \\ a_{21} & a_{22} & \cdots & a_{2n} \\ \vdots & \vdots & \ddots & \vdots \\ a_{m1} & a_{m2} & \cdots & a_{mn} \end{pmatrix}$$
    """#
}
