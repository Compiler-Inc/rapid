import Foundation

final class Valve: NSObject {
    @objc dynamic var turns = 1
}

final class Tank: NSObject {
    @objc dynamic var valve = Valve()
    @objc dynamic var overflow: Valve?
}
