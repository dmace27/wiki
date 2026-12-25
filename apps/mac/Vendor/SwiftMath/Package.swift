// swift-tools-version: 5.9
import PackageDescription

let package = Package(
  name: "SwiftMath",
  platforms: [.macOS(.v14)],
  products: [.library(name: "SwiftMath", targets: ["SwiftMath"])],
  targets: [.target(name: "SwiftMath", resources: [.copy("mathFonts.bundle")])]
)
