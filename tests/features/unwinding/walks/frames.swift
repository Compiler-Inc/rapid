// Functions of every shape between the one that looks at the stack and main.
public typealias Look = (String) -> Void

public protocol Counted {
    var count: Int { get set }
    func passed(_ look: Look) -> Int
}

public struct Wrong: Error {
    public init() {}
}

public final class Shelf: Counted {
    let look: Look
    var kept = 1
    public init(_ look: @escaping Look) { self.look = look }

    public var count: Int {
        get { look("getter"); return kept }
        set { look("setter"); kept = newValue }
    }
    public func passed(_ look: Look) -> Int { look("witness"); return kept }

    public func deep(_ times: Int, _ share: Double) throws -> Int {
        var sum = 0
        for i in 0..<times { sum += i + kept }
        if times > 100 { throw Wrong() }
        look("throwing method")
        return sum + Int(share)
    }
}

/// The access to a requirement is a coroutine; both accessors run below it.
public func grow<T: Counted>(_ value: inout T) { value.count += 1 }

public func generic<T: Counted>(_ value: T, _ look: Look) -> Int {
    let copy = value
    return copy.passed(look) + 1
}

public func swapped<T>(_ value: T, _ change: (T) -> T) -> T { change(value) }

public func large(_ n: Int, _ look: Look) -> Int {
    var many = ((n, 1, 2, 3, 4, 5, 6), (n, 1, 2, 3, 4, 5, 6), (n, 1, 2, 3, 4, 5, 6), [n, n])
    many.1.4 = n
    look("large frame")
    return many.1.4 + many.0.0 + many.3.count
}

public func all(_ look: @escaping Look) -> [Int] {
    var shelf = Shelf(look)
    grow(&shelf)
    let any: any Counted = shelf
    let base = shelf.kept
    return [
        (try? shelf.deep(3, 2.5)) ?? 0,
        generic(shelf, look),
        any.passed(look),
        swapped(4) { look("closure behind a thunk"); return $0 + base },
        [3, 1].map { look("closure of a library function"); return $0 * base }.count,
        large(5, look),
    ]
}
