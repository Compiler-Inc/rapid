protocol Counted { var count: Int { get } }
extension Counted {
    func both(_ other: Self) -> [Int] {
        let `self` = other
        return [count, self.count]
    }
}

final class Box: Counted {
    var count: Int
    init(_ count: Int) { self.count = count }

    static let limit = 7
    static func limits(_ other: Other.Type) -> [Int] {
        let `self` = other
        return [limit, self.limit]
    }
    func next() -> Int { count + 1 }
    func inner(_ other: Box) -> Int {
        func add(_ `self`: Box) -> Int { count * 10 + self.count }
        return add(other)
    }
    func value(_ other: Box) -> Int {
        let `self` = other
        let member = next
        return member() * 10 + self.next()
    }
    func weakly() -> () -> [Int] {
        { [weak self] in
            guard let self else { return [] }
            return [count, next(), self.count]
        }
    }
    func strongly() -> () -> [Int] { { [self] in [count, next()] } }
    func named(_ other: Box) -> () -> Int { { [self = other] in self.count } }
    func quickly(_ other: Box?) -> [Int] {
        guard let `self` = other else { return [count] }
        return [count, self.count]
    }
}

enum Other { static let limit = 8 }
