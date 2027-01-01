final class Token {
    let n: Int
    init(_ n: Int) { self.n = n; print("made", n) }
    deinit { print("gone", n) }
}

/* Set before all of self is: the init accessor runs again, and what was there goes first. */
struct Repeated {
    private var stored: Token
    var x: Token = Token(3) {
        @storageRestrictions(initializes: stored)
        init(v) { print("init"); stored = v }
        get { stored }
        set { print("set"); stored = newValue }
    }
    var b: Int
    init(v: Int) { x = Token(v); b = 1; x = Token(v + 1) }
    init(w: Int, c: Bool) { if c { b = 2; x = Token(w) }; x = Token(w + 1); b = 3 }
}
struct Branched {
    private var stored: Token
    var x: Token {
        @storageRestrictions(initializes: stored)
        init(v) { print("init"); stored = v }
        get { stored }
        set { print("set"); stored = newValue }
    }
    var b: Int
    init(c: Bool) { if c { x = Token(1) }; x = Token(2); b = 1 }
    init(d: Bool) { b = 1; if d { x = Token(1) }; x = Token(2) }
}
final class Shared {
    private var stored: Token
    var x: Token = Token(3) {
        @storageRestrictions(initializes: stored)
        init(v) { print("init"); stored = v }
        get { stored }
        set { print("set"); stored = newValue }
    }
    var b: Int
    init(v: Int) { x = Token(v); b = 1; x = Token(v + 1) }
}
