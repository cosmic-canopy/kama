import UserNotifications

// The extension's principal class: kama's plist names it `Push.NotificationService`, its module's name and its own.
final class NotificationService: UNNotificationServiceExtension {
    override func didReceive(_ request: UNNotificationRequest,
                             withContentHandler contentHandler: @escaping (UNNotificationContent) -> Void) {
        let content = request.content.mutableCopy() as! UNMutableNotificationContent
        content.title = "[kama] " + content.title
        contentHandler(content)
    }
}
