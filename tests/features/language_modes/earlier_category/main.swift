import AppKit

class Editor: NSObject {
    override func controlTextDidEndEditing(_ note: Notification) {
        print(note.name.rawValue)
    }
}

Editor().controlTextDidEndEditing(Notification(name: Notification.Name("finished")))
