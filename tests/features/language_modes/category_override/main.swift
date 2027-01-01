import AppKit
final class Listener: NSObject, NSControlTextEditingDelegate {
    override func controlTextDidEndEditing(_ event: Notification) {
        print(event.name.rawValue)
    }
}
let delegate: NSControlTextEditingDelegate = Listener()
delegate.controlTextDidEndEditing?(Notification(name: Notification.Name("done")))
