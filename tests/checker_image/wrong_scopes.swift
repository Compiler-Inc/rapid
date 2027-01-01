import Foundation
/* The own member is meant, even where only the one of the library would fit. */
struct Steps {
    var index = 0
    func close(_ name: String) {}
    func first() -> Bool { index("a", 97) == nil }
    func shut() { close(1) }
    func value() -> (Int32) -> Int32 { close }
}
struct section { static let size = 1 }
struct Page {
    let section: String
    func size() -> Int { section.size }
}
struct Lexical<T> { let value: T }
struct Shadow {
    func Lexical(_ n: Int) -> Int { n }
    func invalid() -> Int { Lexical<Int>(value: 7).value }
}
func identity<T>(_ t: T) -> T { t }
let specialized = identity<Int>(7)
