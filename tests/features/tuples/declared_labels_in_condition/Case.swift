struct Handle {
    let id: Int
}

protocol Pickable {
    var code: Int { get }
}

enum Alpha: Pickable {
    case one, two
    var code: Int { self == .one ? 1 : 2 }
}

enum Beta: Pickable {
    case three
    var code: Int { 3 }
}

struct Scanner {
    var step = 0

    mutating func nextPair<Item: Pickable>(of type: Item.Type, _ value: Item) -> (match: Item, handle: Handle)? {
        if step >= 2 { return nil }
        step += 1
        return (value, Handle(id: step * 10))
    }

    mutating func nextTriple<Item: Pickable>(of type: Item.Type, _ value: Item) -> (item: Item, handle: Handle, tag: Int)? {
        if step >= 1 { return nil }
        step += 1
        return (value, Handle(id: 99), 7)
    }
}

func runAll() {
    var s = Scanner()
    if let (picked, handle) = s.nextPair(of: Alpha.self, .two) {
        print("if", picked.code, handle.id)
    }
    if let (_, handle) = s.nextPair(of: Beta.self, .three) {
        print("wild", handle.id)
    }
    if let (_, handle) = s.nextPair(of: Alpha.self, .one) {
        print("unreachable", handle.id)
    } else {
        print("done")
    }

    var loop = Scanner()
    while let (picked, handle) = loop.nextPair(of: Alpha.self, .one), picked.code == 1 {
        print("while", picked.code, handle.id)
    }

    var tri = Scanner()
    guard let (item, handle, tag) = tri.nextTriple(of: Beta.self, .three) else {
        print("missing")
        return
    }
    print("guard", item.code, handle.id, tag)
}
