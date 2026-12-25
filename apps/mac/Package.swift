// swift-tools-version: 6.0
// The Mac app. Build it with ./build.sh, which also builds the C++ engine and
// assembles the .app. `swift build` alone compiles the interface only.
import PackageDescription

let package = Package(
  name: "KnowledgeCompiler",
  platforms: [.macOS(.v15)],
  dependencies: [.package(path: "Vendor/SwiftMath")],
  targets: [
    // Everything lives in a library so tests can reach it.
    .target(
      name: "AppCore",
      dependencies: ["SwiftMath"],
      resources: [.copy("Resources/Figtree.ttf"), .copy("Resources/Figtree-OFL.txt")],
      swiftSettings: [.swiftLanguageMode(.v5)]),
    .executableTarget(
      name: "KnowledgeCompiler",
      dependencies: ["AppCore"],
      swiftSettings: [.swiftLanguageMode(.v5)]),
    .testTarget(
      name: "AppCoreTests",
      dependencies: ["AppCore"],
      swiftSettings: [.swiftLanguageMode(.v5)]),
  ]
)
