import AppKit
import CoreText
import SwiftUI

/// Tokens from DESIGN.md. Views use these, never raw colors or font names.
public enum Theme {
  // MARK: Color

  public static let canvas = color(0xF3F5F8, 0x0E1218)
  public static let surface = color(0xFFFFFF, 0x171D26)
  public static let hover = color(0xEAEEF4, 0x212A36)
  public static let border = color(0xD9DFE8, 0x2B3543)
  public static let text = color(0x131A24, 0xEBF0F7)
  public static let muted = color(0x596474, 0x98A4B5)
  public static let primary = color(0x1F5FC4, 0x7DB0FF)
  public static let primaryHover = color(0x194EA3, 0x9BC2FF)
  public static let onPrimary = color(0xFFFFFF, 0x0E1218)
  /// Amber: needs the user's eyes.
  public static let check = color(0x946000, 0xE8B04B)
  /// Green: new, waiting for a yes.
  public static let ready = color(0x157A5B, 0x5CCB9F)
  /// Coral: went wrong.
  public static let failed = color(0xCB3F27, 0xFF8168)

  /// Background for highlighted text in one of the signal colors.
  public static func tint(_ color: NSColor) -> NSColor {
    NSColor(name: nil) { appearance in
      var tinted = color
      appearance.performAsCurrentDrawingAppearance {
        let dark = appearance.bestMatch(from: [.aqua, .darkAqua]) == .darkAqua
        tinted = (color.usingColorSpace(.sRGB) ?? color).withAlphaComponent(dark ? 0.20 : 0.14)
      }
      return tinted
    }
  }

  private static func color(_ light: UInt32, _ dark: UInt32) -> NSColor {
    NSColor(name: nil) { appearance in
      let hex = appearance.bestMatch(from: [.aqua, .darkAqua]) == .darkAqua ? dark : light
      return NSColor(
        srgbRed: CGFloat(hex >> 16 & 0xFF) / 255, green: CGFloat(hex >> 8 & 0xFF) / 255,
        blue: CGFloat(hex & 0xFF) / 255, alpha: 1)
    }
  }

  // MARK: Type

  public static let title = Font(figtree(26, weight: 800))
  public static let heading = Font(figtree(16, weight: 700))
  public static let body = Font(figtree(14, weight: 400))
  public static let strong = Font(figtree(14, weight: 600))
  public static let caption = Font(figtree(12, weight: 400))
  public static let captionStrong = Font(figtree(12, weight: 600))

  /// Figtree at an exact weight. It is a variable font, so the weight is set on
  /// its axis; asking AppKit for "bold" would only find the nearest named one.
  public static func figtree(_ size: CGFloat, weight: CGFloat, italic: Bool = false) -> NSFont {
    _ = registered
    let weightAxis = 0x7767_6874  // 'wght'
    var attributes: [NSFontDescriptor.AttributeName: Any] = [
      .family: "Figtree",
      NSFontDescriptor.AttributeName(kCTFontVariationAttribute as String): [weightAxis: weight],
    ]
    if italic {
      // Figtree's italic is a separate file; a slight slant is enough for emphasis.
      attributes[.matrix] = AffineTransform(m11: size, m12: 0, m21: size * 0.18, m22: size, tX: 0, tY: 0)
    }
    return NSFont(descriptor: NSFontDescriptor(fontAttributes: attributes), size: size)
      ?? .systemFont(ofSize: size, weight: weight >= 600 ? .bold : .regular)
  }

  private static let registered: Bool = {
    guard let url = Resources.bundle.url(forResource: "Figtree", withExtension: "ttf") else { return false }
    return CTFontManagerRegisterFontsForURL(url as CFURL, .process, nil)
  }()

  // MARK: Space and shape

  public static let xs: CGFloat = 4
  public static let sm: CGFloat = 8
  public static let md: CGFloat = 12
  public static let lg: CGFloat = 16
  public static let xl: CGFloat = 24
  public static let xxl: CGFloat = 40
  public static let controlRadius: CGFloat = 8
  public static let panelRadius: CGFloat = 12
  public static let sidebarWidth: CGFloat = 248
  /// Clear space at the top of every plane, for the traffic lights.
  public static let topInset: CGFloat = 28
}

extension Color {
  /// `Color.theme(.muted)` reads better at call sites than `Color(nsColor:)`.
  public static func theme(_ color: NSColor) -> Color { Color(nsColor: color) }
}

/// SwiftPM's generated `Bundle.module` stops the app when the bundle isn't in
/// the place it was built. An assembled .app keeps it in Contents/Resources.
enum Resources {
  static let bundle: Bundle = {
    let name = "KnowledgeCompiler_AppCore.bundle"
    if let url = Bundle.main.resourceURL?.appendingPathComponent(name), let bundle = Bundle(url: url) {
      return bundle
    }
    return .module
  }()
}
