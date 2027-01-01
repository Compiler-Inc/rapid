protocol TokenKind {}

enum Scope {
    struct Box<K: TokenKind>: ~Copyable {
        var value: UInt32
        init(value: UInt32) { self.value = value }
    }

    struct Alpha: TokenKind {}
    struct Beta: TokenKind {}
    struct Gamma: TokenKind {}
}

extension Scope.Box where K == Scope.Alpha {
    func toBeta() -> Scope.Box<Scope.Beta> {
        return Scope.Box(value: value)
    }

    func toGamma() -> Scope.Box<Scope.Gamma> {
        return Scope.Box(value: value + 1)
    }
}
