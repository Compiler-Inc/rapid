public protocol Root {
    func score() -> Int
}
public protocol Mid: Root {}

extension Int: Mid {
    public func score() -> Int { self + 1 }
}
extension Array: Root where Element: Mid {
    public func score() -> Int { count * 10 }
}

public func root<T: Root>(_ marker: T) -> Int { marker.score() }
public func mid<T: Mid>(_ marker: T) -> Int { marker.score() + 2 }
