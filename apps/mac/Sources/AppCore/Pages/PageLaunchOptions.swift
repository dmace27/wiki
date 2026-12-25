import Foundation

/// Launch options for screenshots and measurements of this screen:
///   --page N          open page N
///   --edit LINE       start typing at a line
///   --zoom FACTOR     zoom the page image
///   --tour SECONDS    open every page once, then stay on the last
struct PageLaunchOptions {
  static let current = PageLaunchOptions(CommandLine.arguments)
  var page: Int?
  var editLine: Int?
  var zoom: Double?
  var tour: Double?

  init(_ arguments: [String]) {
    func value(_ name: String) -> String? {
      arguments.firstIndex(of: name).flatMap { $0 + 1 < arguments.count ? arguments[$0 + 1] : nil }
    }
    page = value("--page").flatMap(Int.init)
    editLine = value("--edit").flatMap(Int.init)
    zoom = value("--zoom").flatMap(Double.init)
    tour = value("--tour").flatMap(Double.init)
  }
}
