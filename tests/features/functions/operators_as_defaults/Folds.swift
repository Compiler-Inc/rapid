struct Folds {
    var join: ((Int, Int) -> Int)? = (+)
    var turn: (Double) -> Double = (-)
    let before: (Int, Int) -> Bool = (<)
}

func total(_ a: [Int], by f: (Int, Int) -> Int = (+), same: (Int, Int) -> Bool = (==)) -> Int {
    a.reduce(0, f) + (same(a.count, 2) ? 100 : 0)
}

func best<T: Comparable>(_ a: [T], by f: (T, T) -> Bool = (>)) -> T { a.sorted(by: f)[0] }

func alike<T: Equatable>(_ a: T, _ b: T, by f: (T, T) -> Bool = (==)) -> Bool { f(a, b) }
