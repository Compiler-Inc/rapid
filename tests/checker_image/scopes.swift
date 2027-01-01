import Foundation
/* Names that the C library has too: the member of the type around is meant. */
enum Part { case one, two }
struct Page {
    let section: Part
    let open: () -> Int
    var index = 3
    static let link = 4
    func close() -> Int { 5 }
    func select(_ n: Int) -> Int { n + index }
    func parts() -> [Part] { let s = section; return [s, section] }
    func less(_ n: Int) -> Bool { index < n && section == .one }
    func opened() -> Int { open() }
    func closed() -> Int { let c = close; return c() + close() }
    func all() -> [Int] { [1, 2].map(select) }
    static func at() -> Int { link + 1 }
}
class Base { var time = 1; func signal() -> String { "" } }
class Sub: Base {
    func then() -> Int { time + 1 }
    func sent() -> String { let s = signal(); return s }
}
let page = Page(section: .one, open: { 2 })
let a = page.parts()
let b = page.less(4)
let c = page.opened() + page.closed()
let d = page.all()
let e = Sub().sent()
let f = index("abc", 98)
let g = time(nil)
