enum Tag: Equatable {
    case first
    case second
    case third
}

struct Item: Equatable {
    let raw: Int
    let tag: Tag?
}

struct Spec: Equatable {
    let raw: Int
    let tag: Tag?

    static var alpha: Spec { Spec(raw: 1, tag: nil) }
    static var beta: Spec { Spec(raw: 2, tag: nil) }
    static func tagged(_ t: Tag) -> Spec { Spec(raw: 0, tag: t) }

    static func ~= (lhs: Spec, rhs: Item) -> Bool {
        if let t = lhs.tag { return rhs.tag == t }
        return lhs.raw == rhs.raw
    }
}

func describe(_ item: Item) -> String {
    switch item {
    case .alpha:
        return "alpha"
    case .beta:
        return "beta"
    case .tagged(.first), .tagged(.second):
        return "early"
    case .tagged(.third):
        return "late"
    default:
        return "unknown"
    }
}

func isFirst(_ item: Item) -> Bool {
    if case Spec.tagged(.first) = item { return true }
    return false
}

enum Outer {
    struct Code: Equatable {
        let text: String
        init(_ text: String) { self.text = text }
    }

    enum Result {
        case ok(Code)
        case fail
    }
}

func inspect(_ r: Outer.Result) -> String {
    switch r {
    case .ok(Outer.Code("r")):
        return "carriage"
    case .ok(let code):
        return "other:\(code.text)"
    case .fail:
        return "fail"
    }
}

func run() {
    let items = [
        Item(raw: 1, tag: nil),
        Item(raw: 2, tag: nil),
        Item(raw: 9, tag: .first),
        Item(raw: 9, tag: .second),
        Item(raw: 9, tag: .third),
        Item(raw: 99, tag: nil),
    ]
    for item in items {
        print(describe(item), isFirst(item))
    }
    
    for r in [Outer.Result.ok(Outer.Code("r")), .ok(Outer.Code("n")), .fail] {
        print(inspect(r))
    }

}
