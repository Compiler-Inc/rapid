import Foundation

class Sub: Mid {
    convenience init() {
        self.init(chars: CharacterSet.whitespaces)
    }
    override func tag() -> String { chars == nil ? "nil" : "ws" }
}
