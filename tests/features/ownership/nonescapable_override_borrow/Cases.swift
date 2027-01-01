@available(macOS 26.0, iOS 26.0, *)
struct Token: ~Escapable {
    let value: Int

    @_lifetime(borrow source)
    init(value: Int, source: borrowing String) {
        self.value = value + source.utf8.count
    }
}

@available(macOS 26.0, iOS 26.0, *)
struct NamedToken: ~Escapable {
    let label: String

    @_lifetime(immortal)
    init(label: String) {
        self.label = label
    }
}

@available(macOS 26.0, iOS 26.0, *)
struct Holder: ~Escapable {
    let text: String

    @_lifetime(immortal)
    init(text: String) {
        self.text = text
    }

    var directToken: Token {
        @_lifetime(borrow self)
        get {
            return Token(value: 1, source: text)
        }
    }

    var overriddenToken: Token {
        @_lifetime(borrow self)
        get {
            let t = Token(value: 2, source: text)
            return _overrideLifetime(t, borrowing: self)
        }
    }

    var overriddenNamed: NamedToken {
        @_lifetime(borrow self)
        get {
            let n = NamedToken(label: text)
            return _overrideLifetime(n, borrowing: self)
        }
    }

    var overriddenNamedDirect: NamedToken {
        @_lifetime(borrow self)
        get {
            return _overrideLifetime(NamedToken(label: text), borrowing: self)
        }
    }
}

@available(macOS 26.0, iOS 26.0, *)
func checkHolder(_ s: String) -> [Int] {
    let h = Holder(text: s)
    return [
        h.directToken.value,
        h.overriddenToken.value,
        h.overriddenNamed.label.utf8.count,
        h.overriddenNamedDirect.label.utf8.count,
    ]
}
