import SwiftUI

/// The one filled button on a screen: the next thing to do.
public struct PrimaryButtonStyle: ButtonStyle {
  @Environment(\.isEnabled) private var enabled
  @State private var hovering = false
  public func makeBody(configuration: Configuration) -> some View {
    configuration.label
      .font(Theme.strong)
      .foregroundStyle(Color.theme(Theme.onPrimary))
      .padding(.horizontal, 14).frame(height: 32)
      .background(
        Color.theme(hovering || configuration.isPressed ? Theme.primaryHover : Theme.primary),
        in: .rect(cornerRadius: Theme.controlRadius))
      .opacity(enabled ? 1 : 0.4)
      .contentShape(.rect)
      .onHover { hovering = $0 }
  }
}

/// Everything else: text or an icon with a hover fill.
public struct QuietButtonStyle: ButtonStyle {
  var selected = false
  @Environment(\.isEnabled) private var enabled
  @State private var hovering = false
  public func makeBody(configuration: Configuration) -> some View {
    configuration.label
      .font(Theme.strong)
      .foregroundStyle(Color.theme(Theme.text))
      .padding(.horizontal, 10).frame(minWidth: 32, minHeight: 32)
      .background(
        Color.theme(Theme.hover).opacity(selected || (hovering && enabled) || configuration.isPressed ? 1 : 0),
        in: .rect(cornerRadius: Theme.controlRadius))
      .opacity(enabled ? 1 : 0.4)
      .contentShape(.rect)
      .onHover { hovering = $0 }
  }
}

extension ButtonStyle where Self == PrimaryButtonStyle {
  public static var primary: PrimaryButtonStyle { PrimaryButtonStyle() }
}
extension ButtonStyle where Self == QuietButtonStyle {
  public static var quiet: QuietButtonStyle { QuietButtonStyle() }
  public static func quiet(selected: Bool) -> QuietButtonStyle { QuietButtonStyle(selected: selected) }
}

/// A 1pt line where two planes meet.
public struct Edge: View {
  public enum Axis { case vertical, horizontal }
  let axis: Axis
  public init(_ axis: Axis) { self.axis = axis }
  public var body: some View {
    Color.theme(Theme.border)
      .frame(width: axis == .vertical ? 1 : nil, height: axis == .horizontal ? 1 : nil)
  }
}

/// One short line and at most one button, in the middle of a plane.
public struct EmptyNote<Action: View>: View {
  let title: String
  let detail: String?
  let action: Action
  public init(_ title: String, detail: String? = nil, @ViewBuilder action: () -> Action = { EmptyView() }) {
    self.title = title
    self.detail = detail
    self.action = action()
  }
  public var body: some View {
    VStack(spacing: Theme.md) {
      Text(title).font(Theme.heading)
      if let detail {
        Text(detail).font(Theme.body).foregroundStyle(Color.theme(Theme.muted))
          .multilineTextAlignment(.center).frame(maxWidth: 380)
      }
      action.padding(.top, Theme.xs)
    }
    .foregroundStyle(Color.theme(Theme.text))
    .frame(maxWidth: .infinity, maxHeight: .infinity)
    .padding(Theme.xl)
  }
}

/// A thin determinate bar. An unknown total shows an empty track, because an
/// endless animation would keep the GPU awake for a whole model run.
public struct ProgressLine: View {
  let fraction: Double?
  public init(_ fraction: Double?) { self.fraction = fraction }
  public var body: some View {
    GeometryReader { space in
      Capsule().fill(Color.theme(Theme.border))
      Capsule().fill(Color.theme(Theme.primary)).frame(width: space.size.width * (fraction ?? 0))
    }
    .frame(height: 3)
    .accessibilityElement()
    .accessibilityLabel("Progress")
    .accessibilityValue(fraction.map { "\(Int($0 * 100)) percent" } ?? "Working")
  }
}
