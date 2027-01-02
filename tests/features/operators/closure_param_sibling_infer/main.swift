struct Tok {
    var text: String
    var flag: Bool
}

struct AsyncSpec {
    init?(token: Tok) {
        if token.text != "async" { return nil }
    }
}

struct ThrowsSpec {
    init?(token: Tok) {
        if token.text != "throws" { return nil }
    }
}

enum Err: CustomStringConvertible {
    case a, b
    var description: String {
        switch self {
        case .a: return "a"
        case .b: return "b"
        }
    }
}

func run(x: Tok?, y: Tok?) {
    let f1 = { AsyncSpec(token: $0) != nil || $0.text == "async" }
    let f2 = { AsyncSpec(token: $0) != nil && $0.flag }
    let f3 = { (AsyncSpec(token: $0) != nil) == $0.flag }
    let info = [
        (x, { AsyncSpec(token: $0) != nil || $0.text == "async" }, Err.a),
        (y, { ThrowsSpec(token: $0) != nil }, Err.b),
    ]
    print(f1(Tok(text: "async", flag: false)), f2(Tok(text: "async", flag: true)), f3(Tok(text: "sync", flag: false)))
    for (tok, pred, err) in info {
        if let tok = tok, pred(tok) { print(err) }
    }
}

run(x: Tok(text: "async", flag: true), y: Tok(text: "throws", flag: false))
