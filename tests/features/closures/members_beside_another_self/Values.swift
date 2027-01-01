// A local with the name self beside the self of the method. A member without a base always belongs to the method's own.
struct Point {
    var x: Int
    var y = 1

    func plain(_ other: Point) -> [Int] {
        let `self` = other
        return [x, self.x]
    }
    func unwrapped(_ other: Point?) -> [Int] {
        guard let `self` = other else { return [x] }
        return [x, self.x, sum(), self.sum()]
    }
    func each(_ others: [Point]) -> [Int] {
        var all: [Int] = []
        for `self` in others { all.append(x * 100 + self.x) }
        return all
    }
    func chosen(_ other: Point?) -> [Int] {
        switch other {
        case let `self`?: return [x, self.x]
        case nil: return [x]
        }
    }
    mutating func moved(_ other: Point) -> [Int] {
        var `self` = other
        x += 10
        self.x += 1
        y = self.x
        return [x, y, self.x]
    }
    func mapped(_ other: Point) -> [Int] {
        [1, 2].map { step in
            let `self` = other
            return step + x * 10 + self.x * 100
        }
    }
    func parameters(_ others: [Point]) -> [Int] { others.map { `self` in x * 10 + self.x } }
    func later(_ other: Point) -> () -> Int {
        let `self` = other
        return { x * 10 + self.x }
    }
    func sum() -> Int { x + y }
    var doubled: Int {
        get { let `self` = Point(x: 50); return x * 2 + self.x }
        set { let `self` = Point(x: newValue); x = self.x / 2 }
    }
}

struct Pair<A, B> {
    var a: A
    var b: B
    func with<C>(_ other: Pair<A, C>) -> (A, A, C) {
        let `self` = other
        return (a, self.a, self.b)
    }
}

struct Name {
    var letters: String
    func beside(_ number: Int) -> String {
        let `self` = number
        return letters + String(self + 1)
    }
}
