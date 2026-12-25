import ImageIO
import SwiftUI

/// Decodes page images at the size they are shown, off the main thread, and
/// keeps recent ones in bounded memory.
final class PageImages: @unchecked Sendable {
  static let shared = PageImages()
  static let byteLimit = 40 << 20

  private final class Decoded { let image: CGImage; init(_ image: CGImage) { self.image = image } }
  private let cache = NSCache<NSString, Decoded>()
  private let queue = OperationQueue()

  init() {
    cache.totalCostLimit = Self.byteLimit
    queue.maxConcurrentOperationCount = 2
    queue.qualityOfService = .userInitiated
  }

  /// Round sizes up, so dragging the split a little reuses the same image.
  static func bucket(_ pixels: CGFloat) -> Int { max(Int((pixels / 256).rounded(.up)) * 256, 128) }

  private func key(_ path: String, _ maxPixel: Int) -> NSString { "\(maxPixel) \(path)" as NSString }

  func cached(_ path: String, maxPixel: Int) -> CGImage? {
    cache.object(forKey: key(path, maxPixel))?.image
  }

  /// The image, its longer side at most `maxPixel`. Cancelling the task drops
  /// work that hasn't started. Nil if the file can't be read. Pass false for
  /// `keeping` when one large image shouldn't push the others out.
  func load(_ path: String, maxPixel: Int, keeping: Bool = true) async -> CGImage? {
    if let image = cached(path, maxPixel: maxPixel) { return image }
    let work = Work()
    return await withTaskCancellationHandler {
      await withCheckedContinuation { continuation in
        let operation = BlockOperation { [self] in
          guard !work.isCancelled else { return continuation.resume(returning: nil) }
          continuation.resume(returning: decode(path, maxPixel, keeping))
        }
        // A cancelled operation would never resume its caller, so the work is
        // told to do nothing instead.
        queue.addOperation(operation)
      }
    } onCancel: { work.cancel() }
  }

  /// Decode images the user is likely to want next.
  func prepare(_ paths: [String], maxPixel: Int) async {
    for path in paths where !Task.isCancelled { _ = await load(path, maxPixel: maxPixel) }
  }

  private func decode(_ path: String, _ maxPixel: Int, _ keeping: Bool) -> CGImage? {
    if let image = cached(path, maxPixel: maxPixel) { return image }
    return autoreleasepool {
      let noCache = [kCGImageSourceShouldCache: false] as CFDictionary
      guard let source = CGImageSourceCreateWithURL(URL(fileURLWithPath: path) as CFURL, noCache) else { return nil }
      let options: [CFString: Any] = [
        kCGImageSourceCreateThumbnailFromImageAlways: true, kCGImageSourceCreateThumbnailWithTransform: true,
        kCGImageSourceShouldCacheImmediately: true, kCGImageSourceThumbnailMaxPixelSize: maxPixel,
      ]
      guard let thumbnail = CGImageSourceCreateThumbnailAtIndex(source, 0, options as CFDictionary),
        let image = ownPixels(thumbnail) else { return nil }
      if keeping { cache.setObject(Decoded(image), forKey: key(path, maxPixel), cost: image.bytesPerRow * image.height) }
      return image
    }
  }

  /// The same picture in a bitmap of its own. An ImageIO thumbnail can keep the
  /// whole decoded page alive behind it, several times what the cache counts.
  private func ownPixels(_ image: CGImage) -> CGImage? {
    let space = image.colorSpace.flatMap { $0.model == .rgb && $0.supportsOutput ? $0 : nil } ?? CGColorSpace(name: CGColorSpace.sRGB)!
    guard let context = CGContext(
      data: nil, width: image.width, height: image.height, bitsPerComponent: 8, bytesPerRow: 0, space: space,
      bitmapInfo: CGImageAlphaInfo.premultipliedFirst.rawValue | CGBitmapInfo.byteOrder32Little.rawValue) else { return nil }
    context.interpolationQuality = .none
    context.draw(image, in: CGRect(x: 0, y: 0, width: image.width, height: image.height))
    return context.makeImage()
  }

  private final class Work: @unchecked Sendable {
    private let lock = NSLock()
    private var cancelled = false
    var isCancelled: Bool { lock.withLock { cancelled } }
    func cancel() { lock.withLock { cancelled = true } }
  }
}

/// A page's image, fitted to the space it gets. `maxPixel` is the longer side
/// in pixels, so pass the shown size times the display scale.
struct PageImage: View {
  let path: String
  let maxPixel: Int
  @State private var loaded: (path: String, image: CGImage)?

  var body: some View {
    ZStack {
      if let image = PageImages.shared.cached(path, maxPixel: maxPixel) ?? (loaded?.path == path ? loaded?.image : nil) {
        Image(decorative: image, scale: 1).resizable().aspectRatio(contentMode: .fit)
      } else {
        Color.clear
      }
    }
    .task(id: "\(maxPixel) \(path)") {
      if let image = await PageImages.shared.load(path, maxPixel: maxPixel), !Task.isCancelled { loaded = (path, image) }
    }
  }
}
