func kept<T>(_ keep: Bool, _ value: T) -> T? { keep ? value : nil }
func made<T>(_ make: Bool, _ value: () throws -> T) rethrows -> T? { make ? try value() : nil }
func pair(_ n: Int) -> (Int, Double)? { n > 0 ? (n, 0.5) : nil }
func step(_ up: Bool?) -> ((Int) -> Int)? {
    let add: (Int) -> Int = { $0 + 1 }
    let less: (Int) -> Int = { $0 - 1 }
    guard let up else { return nil }
    return up ? add : less
}
func twice<T>(_ outer: Bool, _ inner: T?) -> T?? { outer ? inner : .none }
