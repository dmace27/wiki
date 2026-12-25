// Draws AppIcon.icns: swift Resources/make-icon.swift, run from apps/mac.
// A handwritten line at the top of a page becomes typed lines below it.
import AppKit

func draw(_ pixels: Int) -> Data {
  let context = CGContext(data: nil, width: pixels, height: pixels, bitsPerComponent: 8, bytesPerRow: 0,
    space: CGColorSpace(name: CGColorSpace.sRGB)!, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
  let unit = CGFloat(pixels) / 1024
  context.scaleBy(x: unit, y: unit)
  func color(_ hex: UInt32) -> CGColor {
    CGColor(srgbRed: CGFloat(hex >> 16 & 255) / 255, green: CGFloat(hex >> 8 & 255) / 255, blue: CGFloat(hex & 255) / 255, alpha: 1)
  }
  func fill(_ rect: CGRect, _ radius: CGFloat, _ hex: UInt32) {
    context.addPath(CGPath(roundedRect: rect, cornerWidth: radius, cornerHeight: radius, transform: nil))
    context.setFillColor(color(hex))
    context.fillPath()
  }
  fill(CGRect(x: 100, y: 100, width: 824, height: 824), 186, 0x1F5FC4)
  fill(CGRect(x: 282, y: 222, width: 460, height: 580), 44, 0xFFFFFF)
  let ink = CGMutablePath()
  ink.move(to: CGPoint(x: 352, y: 640))
  ink.addCurve(to: CGPoint(x: 462, y: 690), control1: CGPoint(x: 392, y: 760), control2: CGPoint(x: 452, y: 760))
  ink.addCurve(to: CGPoint(x: 560, y: 690), control1: CGPoint(x: 474, y: 590), control2: CGPoint(x: 520, y: 590))
  ink.addCurve(to: CGPoint(x: 672, y: 672), control1: CGPoint(x: 592, y: 770), control2: CGPoint(x: 612, y: 620))
  context.addPath(ink)
  context.setStrokeColor(color(0x1F5FC4))
  context.setLineWidth(38)
  context.setLineCap(.round)
  context.strokePath()
  for (row, width) in [320, 320, 210].enumerated() {
    fill(CGRect(x: 352, y: 498 - row * 92, width: width, height: 34), 17, 0xA9B5C5)
  }
  return NSBitmapImageRep(cgImage: context.makeImage()!).representation(using: .png, properties: [:])!
}

let folder = FileManager.default.temporaryDirectory.appendingPathComponent("AppIcon-\(getpid()).iconset")
try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
for size in [16, 32, 128, 256, 512] {
  try draw(size).write(to: folder.appendingPathComponent("icon_\(size)x\(size).png"))
  try draw(size * 2).write(to: folder.appendingPathComponent("icon_\(size)x\(size)@2x.png"))
}
let tool = Process()
tool.executableURL = URL(fileURLWithPath: "/usr/bin/iconutil")
tool.arguments = ["-c", "icns", folder.path, "-o", "Resources/AppIcon.icns"]
try tool.run()
tool.waitUntilExit()
exit(tool.terminationStatus)
