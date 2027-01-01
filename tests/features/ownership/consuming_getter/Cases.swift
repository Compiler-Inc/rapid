final class Token {
    let label: String
    nonisolated(unsafe) static var alive = 0
    init(_ label: String) {
        self.label = label
        Token.alive += 1
    }
    deinit {
        Token.alive -= 1
    }
}

struct Handle {
    var token: Token

    struct View {
        var handle: Handle
    }

    var view: View {
        __consuming get {
            View(handle: self)
        }
        _modify {
            var tmp = View(handle: self)
            yield &tmp
            self = tmp.handle
        }
    }

    var tag: String {
        consuming get {
            token.label
        }
    }

    var borrowedTag: String {
        borrowing get {
            token.label
        }
    }

    func prefixed(_ p: String, with other: consuming View) -> Handle {
        Handle(token: Token(p + other.handle.token.label))
    }
}

func runConsumingGetter() {
    do {
        var h = Handle(token: Token("a"))
        h = h.prefixed("p:", with: h.view)
        print(h.tag, h.borrowedTag, Token.alive)
        let copy = h.view
        h = Handle(token: Token("b"))
        print(copy.handle.tag, h.tag, Token.alive)
    }
    print("alive", Token.alive)
}
