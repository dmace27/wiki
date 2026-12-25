import ImageIO
import SwiftUI

/// A notes page, fitted to the width it gets.
///
/// A thin stand-in for the shared PageImage view: to swap that in, change the
/// body here and delete `PageThumbnails`.
struct SourceImage: View {
  let path: String
  /// Wide enough for the panel zoomed to twice its size on a Retina screen.
  private static let pixels = 1700
  @State private var image: CGImage?

  var body: some View {
    ZStack {
      if let image = image ?? PageThumbnails.cached(path) {
        Image(decorative: image, scale: 1).resizable().scaledToFit()
      } else {
        // The usual shape of a page, so the text below doesn't jump.
        Color.theme(Theme.surface).aspectRatio(8.5 / 11, contentMode: .fit)
      }
    }
    .task(id: path) { image = await PageThumbnails.load(path, pixels: Self.pixels) }
  }
}

private enum PageThumbnails {
  /// A few pages, so stepping back and forth between citations is instant.
  nonisolated(unsafe) private static let cache: NSCache<NSString, CGImage> = {
    let cache = NSCache<NSString, CGImage>()
    cache.countLimit = 4
    return cache
  }()

  static func cached(_ path: String) -> CGImage? { cache.object(forKey: path as NSString) }

  static func load(_ path: String, pixels: Int) async -> CGImage? {
    if let image = cached(path) { return image }
    return await Task.detached(priority: .userInitiated) {
      guard let source = CGImageSourceCreateWithURL(URL(fileURLWithPath: path) as CFURL, nil),
        let image = CGImageSourceCreateThumbnailAtIndex(source, 0, [
          kCGImageSourceCreateThumbnailFromImageAlways: true, kCGImageSourceCreateThumbnailWithTransform: true,
          kCGImageSourceShouldCacheImmediately: true, kCGImageSourceThumbnailMaxPixelSize: pixels,
        ] as CFDictionary) else { return nil }
      cache.setObject(image, forKey: path as NSString)
      return image
    }.value
  }
}
