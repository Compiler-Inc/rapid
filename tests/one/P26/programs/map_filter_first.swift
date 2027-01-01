// map, filter and first(where:) on several collections, with closures that capture, that throw, and with method values.

struct Stop: Error { let at: Int }

final class Token {
    let id: Int
    init(_ id: Int) { self.id = id }
    deinit { print("token \(id) gone") }
}

struct Point: Equatable { var x: Int, y: Int }

func check(_ n: Int, limit: Int) throws -> Bool {
    if n > limit { throw Stop(at: n) }
    return n % 2 == 0
}

func plain() {
    let numbers = [3, 4, 5, 6], factor = 10
    print(numbers.map { $0 * factor }, numbers.filter { $0 > 4 }, numbers.first { $0 > 4 } as Any)
    print(numbers.map(String.init), numbers.map { Point(x: $0, y: -$0) }.filter { $0.x != 4 }.map(\.y))
    print((1...4).map { $0 * $0 }, "hello".map { $0 == "l" }, "a1b2".filter(\.isNumber))
    print(["a": 1, "b": 2].filter { $0.value > 1 }, [1, 2, 3].dropFirst().map { $0 })
    print([Int]().map { $0 + 1 }, [Int]().first { _ in true } as Any)
    print(numbers.first { $0 == 9 } == nil, Optional(3).map { $0 + 1 } as Any, (nil as Int?).map { $0 + 1 } as Any)
}

func throwing(limit: Int) {
    let numbers = [1, 2, 3, 4]
    do {
        print("map", try numbers.map { try check($0, limit: limit) })
        print("filter", try numbers.filter { try check($0, limit: limit) })
    } catch { print("caught", error) }
    do { print("first", try numbers.first { try check($0 + 1, limit: limit) } as Any) } catch { print("caught", error) }
}

func references(failing: Int) {
    do {
        let tokens = try [1, 2, 3].map { n -> Token in
            if n == failing { throw Stop(at: n) }
            return Token(n)
        }
        print("kept", tokens.filter { $0.id != 2 }.count, tokens.first { $0.id == 3 }!.id)
    } catch { print("caught", error) }
}

func generic<C: Collection, T>(_ c: C, _ f: (C.Element) throws -> T?) rethrows -> [T] {
    try c.map(f).filter { $0 != nil }.map { $0! }
}

plain()
throwing(limit: 4)
throwing(limit: 2)
references(failing: 0)
references(failing: 3)
print(generic(["1", "x", "3"]) { Int($0) })
