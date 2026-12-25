import SwiftUI

/// The notebook seen from its edge: one thin bar per page. Every page fits at
/// once, so it never scrolls and costs one drawing, not a view per page.
///
/// Pages that need the user stand taller in amber. A page that couldn't be read
/// is coral and broken in two. Settled pages sink back. The open one is tallest.
struct PageEdgeStrip: View {
  struct Mark: Equatable {
    enum Kind { case settled, check, failed }
    var number: Int
    var kind: Kind
    var words: String
    var imagePath: String?
  }
  let marks: [Mark]
  let current: Int
  let onOpen: (Int) -> Void
  @State private var pointed: Int?

  private static let height: CGFloat = 32
  private static let widestSlot: CGFloat = 12
  private static let previewSize = CGSize(width: 128, height: 188)

  var body: some View {
    GeometryReader { space in
      let slot = min(space.size.width / CGFloat(max(marks.count, 1)), Self.widestSlot)
      let page = { (x: CGFloat) in min(max(Int(x / slot), 0), marks.count - 1) }
      Canvas { context, _ in
        for index in marks.indices { draw(index, slot: slot, in: context) }
      }
      .frame(width: slot * CGFloat(marks.count))
      .contentShape(.rect)
      .onContinuousHover { phase in
        if case .active(let place) = phase { pointed = page(place.x) } else { pointed = nil }
      }
      // Dragging looks through the notebook; letting go opens the page.
      .gesture(DragGesture(minimumDistance: 0)
        .onChanged { pointed = page($0.location.x) }
        .onEnded { onOpen(page($0.location.x)); pointed = nil })
      .overlay(alignment: .topLeading) {
        if let pointed, marks.indices.contains(pointed) {
          let middle = (CGFloat(pointed) + 0.5) * slot - Self.previewSize.width / 2
          preview(marks[pointed])
            .offset(x: min(max(middle, 0), max(space.size.width - Self.previewSize.width, 0)), y: -Self.previewSize.height - Theme.sm)
            .allowsHitTesting(false)
        }
      }
    }
    .frame(height: Self.height)
    .accessibilityElement()
    .accessibilityLabel("Pages")
    .accessibilityValue(marks.indices.contains(current) ? "Page \(marks[current].number) of \(marks.count), \(marks[current].words)" : "")
    .accessibilityAdjustableAction { direction in
      onOpen(min(max(current + (direction == .increment ? 1 : -1), 0), marks.count - 1))
    }
  }

  private func draw(_ index: Int, slot: CGFloat, in context: GraphicsContext) {
    let kind = marks[index].kind, isCurrent = index == current
    let tall: CGFloat = isCurrent ? 26 : index == pointed ? 20 : kind == .settled ? 8 : 14
    let gap: CGFloat = slot > 6 ? 3 : 1.5
    let width = isCurrent ? max(slot - gap, 3) : max(slot - gap, 1)
    let bar = CGRect(x: (CGFloat(index) + 0.5) * slot - width / 2, y: (Self.height - tall) / 2, width: width, height: tall)
    let color = switch kind {
    case .check: Theme.check
    case .failed: Theme.failed
    case .settled: isCurrent ? Theme.text : Theme.muted.withAlphaComponent(0.45)
    }
    var pieces = [bar]
    if kind == .failed {
      let break_: CGFloat = 4, half = (tall - break_) / 2
      pieces = [CGRect(x: bar.minX, y: bar.minY, width: width, height: half),
                CGRect(x: bar.minX, y: bar.maxY - half, width: width, height: half)]
    }
    for piece in pieces {
      context.fill(Path(roundedRect: piece, cornerRadius: min(width / 2, 2)), with: .color(.theme(color)))
    }
  }

  private func preview(_ mark: Mark) -> some View {
    VStack(spacing: Theme.xs) {
      Group {
        if let path = mark.imagePath { PageImage(path: path, maxPixel: 320) } else { Color.theme(Theme.canvas) }
      }
      .frame(maxHeight: .infinity)
      Text("Page \(mark.number), \(mark.words)").font(Theme.caption).lineLimit(1)
    }
    .padding(Theme.sm)
    .frame(width: Self.previewSize.width, height: Self.previewSize.height)
    .background(Color.theme(Theme.surface), in: .rect(cornerRadius: Theme.panelRadius))
    .overlay { RoundedRectangle(cornerRadius: Theme.panelRadius).strokeBorder(Color.theme(Theme.border)) }
  }
}
