import Foundation

extension Notification.Name {
    static let doorOpened = Notification.Name("door.opened")
    static let doorClosed = Notification.Name(rawValue: "door.closed")
}

func text(of name: Notification.Name) -> String {
    name.rawValue
}

func name(_ text: String) -> Notification.Name {
    .init(text)
}

func longer(_ name: Notification.Name) -> Notification.Name {
    Notification.Name(name.rawValue + ".again and again, so that it is no short text")
}
