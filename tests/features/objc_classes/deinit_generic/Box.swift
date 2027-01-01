import Foundation

class Box<Value>: NSObject {
    var value: Value
    let tell: (String) -> Void
    init(_ value: Value, tell: @escaping (String) -> Void) {
        self.value = value
        self.tell = tell
        super.init()
    }
    deinit { tell("box of \(Value.self) \(value)") }
}

final class Pair<A, B>: Box<A> {
    var other: B
    init(_ a: A, _ b: B, tell: @escaping (String) -> Void) {
        other = b
        super.init(a, tell: tell)
    }
}
