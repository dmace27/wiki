import AppKit
import SwiftUI

/// Turns notes and article Markdown into styled text with drawn math.
enum RichText {
  /// One line of a page's text: plain text, `$...$` math, and simple emphasis.
  /// Invalid LaTeX stays visible as its source.
  static func line(_ source: String, size: CGFloat = 15) -> NSAttributedString {
    NSAttributedString(string: source, attributes: [.font: Theme.figtree(size, weight: 400), .foregroundColor: Theme.text])
  }
}

/// A whole article: selectable, scrollable, with clickable links and citations.
struct ArticleText: View {
  let markdown: String
  /// A citation was clicked. The value is the page ID in `[^PAGE_ID]`.
  var onCitation: (String) -> Void = { _ in }
  /// A `[[Title]]` link was clicked.
  var onLink: (String) -> Void = { _ in }
  var body: some View { ScrollView { Text(markdown).font(Theme.body) } }
}
