import AppKit
import SwiftUI

/// Zoom commands for the page image. The keyboard and the pinch share one state.
@MainActor final class PageZoom {
  fileprivate weak var view: PageScrollView?
  func zoom(by factor: CGFloat) { view?.zoom(by: factor) }
  func fit() { view?.zoom(to: 1) }
}

/// The page, fitted to its plane. Pinch or Cmd +/- zooms, scrolling pans. The
/// zoom stays from page to page, since small writing is small on every page.
struct PageImageView: NSViewRepresentable {
  let path: String?
  let label: String
  let zoom: PageZoom
  /// Pages to decode ahead, most likely first.
  let neighbors: [String]

  func makeNSView(context: Context) -> PageScrollView {
    let view = PageScrollView()
    zoom.view = view
    return view
  }
  func updateNSView(_ view: PageScrollView, context: Context) {
    view.paper.setAccessibilityLabel(label)
    view.show(path, neighbors: neighbors)
  }
}

final class PageScrollView: NSScrollView {
  /// Room around a fitted page.
  private static let margin: CGFloat = 16
  /// Enough for close reading. Only the page on screen is ever this large.
  private static let zoomedPixelLimit = 3072

  let paper = Paper()
  private var path: String?
  private var neighbors: [String] = []
  private var aspect: CGFloat = 8.5 / 11
  private var shown: (path: String, pixels: Int)?
  private var loading: Task<Void, Never>?
  private var loadingKey: String?

  /// Draws nothing itself: the layer shows the decoded image without a copy.
  final class Paper: NSView {
    override init(frame: NSRect) {
      super.init(frame: frame)
      wantsLayer = true
      layerContentsRedrawPolicy = .never
      layer?.contentsGravity = .resize
      layer?.minificationFilter = .trilinear
      setAccessibilityElement(true)
      setAccessibilityRole(.image)
    }
    required init?(coder: NSCoder) { fatalError("not used") }
    override var isFlipped: Bool { true }
  }

  /// Keeps a page smaller than the plane in its middle.
  private final class CenteringClipView: NSClipView {
    override func constrainBoundsRect(_ proposed: NSRect) -> NSRect {
      var bounds = super.constrainBoundsRect(proposed)
      guard let page = documentView?.frame else { return bounds }
      if bounds.width > page.width { bounds.origin.x = (page.width - bounds.width) / 2 }
      if bounds.height > page.height { bounds.origin.y = (page.height - bounds.height) / 2 }
      return bounds
    }
  }

  init() {
    super.init(frame: .zero)
    contentView = CenteringClipView()
    documentView = paper
    drawsBackground = false
    contentView.drawsBackground = false
    allowsMagnification = true
    minMagnification = 1
    maxMagnification = 6
    hasHorizontalScroller = true
    hasVerticalScroller = true
    autohidesScrollers = true
    scrollerStyle = .overlay
    automaticallyAdjustsContentInsets = false
    NotificationCenter.default.addObserver(
      self, selector: #selector(zoomEnded), name: NSScrollView.didEndLiveMagnifyNotification, object: self)
  }
  required init?(coder: NSCoder) { fatalError("not used") }

  override func viewDidMoveToWindow() {
    super.viewDidMoveToWindow()
    if window == nil { loading?.cancel(); loadingKey = nil } else { load() }
  }

  func show(_ path: String?, neighbors: [String]) {
    self.neighbors = neighbors
    if path != self.path {
      self.path = path
      // Start each page at its top, at the same zoom.
      contentView.scroll(to: NSPoint(x: contentView.bounds.minX, y: 0))
      reflectScrolledClipView(contentView)
    }
    load()
  }

  override func layout() {
    super.layout()
    fitPaper()
    load()
  }

  /// At magnification 1 the whole page fits the plane.
  private func fitPaper() {
    let room = CGSize(width: max(bounds.width - 2 * Self.margin, 1), height: max(bounds.height - 2 * Self.margin, 1))
    let width = min(room.width, room.height * aspect)
    let size = CGSize(width: width.rounded(), height: (width / aspect).rounded())
    guard paper.frame.size != size else { return }
    paper.setFrameSize(size)
    contentView.scroll(to: contentView.constrainBoundsRect(contentView.bounds).origin)
  }

  private var pixels: Int {
    let scale = window?.backingScaleFactor ?? 2
    let fitted = max(paper.frame.width, paper.frame.height) * scale
    if magnification <= 1.01 { return PageImages.bucket(fitted) }
    return min(PageImages.bucket(fitted * magnification), max(Self.zoomedPixelLimit, PageImages.bucket(fitted)))
  }

  private func load() {
    guard window != nil, bounds.width > 1 else { return }
    guard let path else { loading?.cancel(); loadingKey = nil; put(nil); shown = nil; return }
    let pixels = pixels
    let key = "\(pixels) \(path) \(neighbors.joined())"
    guard key != loadingKey else { return }
    loadingKey = key
    loading?.cancel()
    let fitted = PageImages.bucket(max(paper.frame.width, paper.frame.height) * (window?.backingScaleFactor ?? 2))
    if shown?.path == path, let shown, shown.pixels >= pixels {
      // Already sharp enough.
    } else if let image = PageImages.shared.cached(path, maxPixel: pixels) {
      put(image)
      shown = (path, pixels)
    } else if shown?.path != path, let image = PageImages.shared.cached(path, maxPixel: fitted) {
      // A zoomed page appears at once and sharpens a moment later.
      put(image)
      shown = (path, fitted)
    } else if shown?.path != path {
      // Never leave another page's handwriting beside this page's text.
      put(nil)
      shown = nil
    }
    let isSharp = shown?.path == path && (shown?.pixels ?? 0) >= pixels
    loading = Task { [weak self, neighbors] in
      if !isSharp {
        let image = await PageImages.shared.load(path, maxPixel: pixels, keeping: pixels <= fitted)
        guard !Task.isCancelled else { return }
        if let self, let image {
          put(image)
          shown = (path, pixels)
        }
      }
      // Neighbors are decoded at the fitted size, or a zoomed notebook would
      // push everything else out of the cache.
      await PageImages.shared.prepare(neighbors, maxPixel: fitted)
    }
  }

  private func put(_ image: CGImage?) {
    CATransaction.begin()
    CATransaction.setDisableActions(true)
    if let image {
      let new = CGFloat(image.width) / CGFloat(max(image.height, 1))
      if abs(new - aspect) > 0.005 { aspect = new; fitPaper() }
    }
    // Core Animation keeps its own copy for as long as the image object lives.
    // A new object over the same pixels lets that copy go with the page, where
    // showing the cached one would double the cost of the whole cache.
    paper.layer?.contents = image?.copy()
    CATransaction.commit()
  }

  func zoom(by factor: CGFloat) { zoom(to: magnification * factor) }
  func zoom(to value: CGFloat) {
    let visible = contentView.bounds
    setMagnification(min(max(value, minMagnification), maxMagnification), centeredAt: NSPoint(x: visible.midX, y: visible.midY))
    load()
  }
  @objc private func zoomEnded() { load() }
}
