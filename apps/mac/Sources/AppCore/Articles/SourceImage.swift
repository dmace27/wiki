import SwiftUI

/// A notes page, fitted to the width it gets.
struct SourceImage: View {
  let path: String

  var body: some View {
    // Wide enough for the panel zoomed to twice its size on a Retina screen.
    PageImage(path: path, maxPixel: PageImages.bucket(1700))
  }
}
