import Foundation

func slot(_ a: Int, _ b: Int) -> Int { a + b }

final class Holder: NSObject {
    @objc var slot: NSObject?
    @objc var note: NSObject?

    @objc class func selectorNames() -> [String] {
        return [
            NSStringFromSelector(#selector(getter: note)),
            NSStringFromSelector(#selector(getter: slot)),
            NSStringFromSelector(#selector(setter: slot)),
        ]
    }
}
