SwiftMath 1.8.1 (commit 404bdc709e43d0940e27969db0d98adc6ff39c4b), copied from
https://github.com/mgriebling/SwiftMath. MIT license, see LICENSE.

It draws LaTeX with Core Text, so the app needs no web view. Only the Latin
Modern and Fira Math fonts are kept.

Changes to the original:

- `Embedding.swift` is new. It lays a formula out in pieces that can wrap with
  the text around them, draws in the context's color so light and dark mode need
  no second layout, and lists every symbol that was laid out, so the app can
  tell when one went missing.
- `MathFont.swift` also finds its fonts inside an assembled .app, and no longer
  prints when it loads one.
- `MTMathListDisplay.swift`: a stretched glyph or box without a color uses
  the context's color instead of black, and the radical's glyph can be read.
- `\cancel` lines go a little past their content. They used to disappear behind
  the stroke of an italic x.
- `MTTypesetter.swift`: Fira Math's `\vec` arrow is drawn larger, because it
  looked like a dot. `\overrightarrow` finds its arrow in that font too.
- `MTDisplayGenerator.swift`: scripts after a fence, matrix, or fraction sit at
  its top and bottom, as in TeX, not at the height for a single letter.
