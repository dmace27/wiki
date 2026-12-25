import SwiftUI

/// The user's own page behind a citation: the passage the article used, and
/// the page it came from.
struct CitationPanel: View {
  let citations: CitationReader
  @State private var zoomed = false

  private var id: String { citations.selectedID ?? "" }
  private var page: SourcePage? { citations.pages[id] }
  private var source: NewArticle.Source? { citations.sources[id] }
  private var name: String { page?.noteName ?? source?.noteName ?? "" }
  private var number: Int? { page?.pageNumber ?? source?.pageNumber }

  var body: some View {
    VStack(spacing: 0) {
      header
      GeometryReader { space in
        ScrollView(zoomed ? [.horizontal, .vertical] : .vertical) {
          VStack(alignment: .leading, spacing: Theme.lg) {
            passage
            if let path = page?.imagePath {
              Button { zoomed.toggle() } label: { SourceImage(path: path) }
                .buttonStyle(.plain)
                .help(zoomed ? "Fit the page" : "Enlarge the page")
                .accessibilityLabel("Page \(number ?? 0) of \(name)")
            } else if let failure = citations.failures[id] {
              Text(failure).foregroundStyle(Color.theme(Theme.muted))
            }
            if source?.quotes.isEmpty ?? true, let text = page?.text, !text.isEmpty { lines(text) }
          }
          .frame(width: max(0, space.size.width * (zoomed ? 2 : 1) - 2 * Theme.lg), alignment: .leading)
          .padding([.horizontal, .bottom], Theme.lg)
        }
        // A new citation starts at its passage, not where the last one was left.
        .id(id)
      }
    }
    .background(Color.theme(Theme.canvas))
    .onChange(of: id) { zoomed = false }
    .accessibilityElement(children: .contain)
    .accessibilityLabel("Source page")
  }

  private var header: some View {
    VStack(alignment: .leading, spacing: 0) {
      HStack(spacing: 0) {
        if citations.order.count > 1, let position = citations.position {
          arrow("chevron.left", "Previous source page (←)", -1, enabled: position > 0)
          Text("\(position + 1) of \(citations.order.count)")
            .font(Theme.caption).monospacedDigit().foregroundStyle(Color.theme(Theme.muted))
          arrow("chevron.right", "Next source page (→)", 1, enabled: position + 1 < citations.order.count)
        }
        Spacer()
        Button { citations.close() } label: { Image(systemName: "xmark") }
          .buttonStyle(.quiet).help("Close (Esc)").accessibilityLabel("Close source page")
      }
      .padding(.horizontal, -Theme.sm)
      VStack(alignment: .leading, spacing: 2) {
        Text(name).font(Theme.heading).lineLimit(2).help(name)
        if let number { Text("Page \(number)").font(Theme.caption).foregroundStyle(Color.theme(Theme.muted)) }
      }
      .padding(.top, Theme.xs)
    }
    .padding(.top, Theme.topInset).padding([.horizontal, .bottom], Theme.lg)
  }

  private func arrow(_ icon: String, _ label: String, _ offset: Int, enabled: Bool) -> some View {
    Button { citations.step(offset) } label: { Image(systemName: icon) }
      .buttonStyle(.quiet).disabled(!enabled).help(label).accessibilityLabel(label)
  }

  @ViewBuilder private var passage: some View {
    if let quotes = source?.quotes, !quotes.isEmpty {
      VStack(alignment: .leading, spacing: Theme.sm) {
        ForEach(Array(quotes.enumerated()), id: \.offset) { _, quote in lines(quote) }
      }
      .padding(.leading, Theme.md)
      .overlay(alignment: .leading) { Color.theme(Theme.primary).frame(width: 2) }
    }
  }

  private func lines(_ text: String) -> some View {
    VStack(alignment: .leading, spacing: Theme.xs) {
      ForEach(Array(text.split(separator: "\n").enumerated()), id: \.offset) { _, line in
        Text(AttributedString(RichText.line(String(line)))).textSelection(.enabled)
      }
    }
    .fixedSize(horizontal: false, vertical: true)
  }
}
