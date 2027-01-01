nonisolated(unsafe) var chosen: [String] = []

func larger<T: Comparable>(_ a: T, _ b: T) -> T {
    chosen.append("\(T.self)")
    return a < b ? b : a
}

func same<T>(_ a: T) -> T {
    chosen.append("\(T.self)")
    return a
}

func first<T>(_ list: [T]) -> T {
    chosen.append("\(T.self)")
    return list[0]
}

func either<T>(_ a: T?, _ b: T) -> T {
    chosen.append("\(T.self)")
    return a ?? b
}
