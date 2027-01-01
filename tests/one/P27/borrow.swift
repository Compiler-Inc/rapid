private final class Token {
    let value: UInt64
    init(_ value: UInt64) { self.value = value }
}

@_silgen_name("borrow_object")
private func roundTrip(_ value: consuming Token) -> Token

@_silgen_name("borrow_word")
private func identity(_ value: UInt64) -> UInt64

@main
private enum Borrow {
    @inline(never)
    static func check(_ value: UInt64) {
        weak var observer: Token?
        do {
            let token = Token(value)
            observer = token
            let result = roundTrip(consume token)
            precondition(observer === result && result.value == identity(value))
            withExtendedLifetime(result) {}
        }
        precondition(observer == nil)
    }

    static func main() {
        for i in 0..<1024 { check(UInt64(i) &* 0xd721_9273_a324_3cfb) }
        check(.max)
        print("P27 borrowed references and integer storage passed")
    }
}
