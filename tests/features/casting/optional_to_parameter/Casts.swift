// A type parameter may be an Optional itself, so a cast to it leaves the levels of the value that it could hold.
func isType<S, T>(_ x: S?, _: T.Type) -> Bool { x is T }
func softly<T>(_ x: Int?, to _: T.Type) -> T? { x as? T }
func hard<T>(_ x: Int?, to _: T.Type) -> T { x as! T }
func softlyTwice<T>(_ x: Int??, to _: T.Type) -> T? { x as? T }
func softlyOptional<T>(_ x: Int??, to _: T.Type) -> T?? { x as? T? }
func hardOptional<T>(_ x: Int??, to _: T.Type) -> T? { x as! T? }
func raw<T>(_ x: Any?, or other: T) -> T { x as? T ?? other }
func bound<T: AnyObject>(_ x: AnyObject?, to _: T.Type) -> T? { x as? T }
func number<T: BinaryInteger>(_ x: Int?, to _: T.Type) -> T? { x as? T }

struct Settings {
    var stored: [String: Any?] = ["set": 1, "nothing": Optional<Any>.none]
    subscript<V>(_ key: String, or other: V) -> V {
        guard let value = stored[key] else { return other }
        return value as? V ?? other
    }
}

extension Sequence {
    func holds(_ x: Int?) -> Bool { x is Element }
    func first(like x: Int?) -> Element? { x as? Element }
}
