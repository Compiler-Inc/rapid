struct TopFailure: Error {
    let code: Int
}

enum Pair<A, B> {
    case left(A)
    case right(B)
}

struct Basket<Element>: RandomAccessCollection {
    var items: [Element]
    var startIndex: Int { items.startIndex }
    var endIndex: Int { items.endIndex }
    subscript(position: Int) -> Element { items[position] }

    init(_ elements: some Sequence<Element>) {
        self.items = Array(elements)
    }

    init(_ elements: some Sequence<Result<Element, some Error>>) throws {
        self.items = try elements.map { try $0.get() }
    }
}

func collectGeneric<E: Error>(_ xs: [Result<Int, E>]) -> String {
    var parts: [String] = []
    for item in xs {
        switch item {
        case .success(let v): parts.append("ok:\(v)")
        case .failure: parts.append("err")
        }
    }
    return parts.joined(separator: ",")
}

func collectPair(_ xs: [Pair<Int, some Error>]) -> String {
    var parts: [String] = []
    for item in xs {
        switch item {
        case .left(let v): parts.append("L:\(v)")
        case .right: parts.append("R")
        }
    }
    return parts.joined(separator: ",")
}

func runLocalErrorCases() -> String {
    struct LocalFailure: Error {
        let code: Int
    }
    var out: [String] = []
    do {
        _ = try Basket<Int>([Result.failure(LocalFailure(code: 1))])
        out.append("unexpected")
    } catch let e as LocalFailure {
        out.append("local1:\(e.code)")
    } catch {
        out.append("other")
    }
    do {
        _ = try Basket<Int>([.success(10), Result.failure(LocalFailure(code: 2)), .success(20)])
        out.append("unexpected")
    } catch let e as LocalFailure {
        out.append("local2:\(e.code)")
    } catch {
        out.append("other")
    }
    return out.joined(separator: " ")
}
