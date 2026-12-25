import Foundation
import UserNotifications

/// Tells the user that long work finished while they were elsewhere.
enum Notifier {
  /// Notifications need a real app bundle; `swift build` output has none.
  private static let available = Bundle.main.bundleIdentifier != nil && Bundle.main.bundlePath.hasSuffix(".app")

  static func prepare() {
    guard available else { return }
    UNUserNotificationCenter.current().requestAuthorization(options: [.alert, .sound]) { _, _ in }
  }

  static func tell(_ title: String, _ body: String) {
    guard available else { return }
    let content = UNMutableNotificationContent()
    content.title = title
    content.body = body
    UNUserNotificationCenter.current().add(UNNotificationRequest(identifier: UUID().uuidString, content: content, trigger: nil))
  }
}
