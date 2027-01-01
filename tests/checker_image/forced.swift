enum Hue { case red, blue }
struct Item {
    init() {}
    init?(x: Int) { return nil }
    static let plain = Item()
    static var maybe: Item? { nil }
    static func make() -> Item? { nil }
    static func pass(_ item: Item?) -> Item? { item }
    var next: Item? { nil }
    func or(_ item: Item?) -> Item? { item }
}

let a: Hue? = .some(.blue)!
let b: Hue? = .none!
let c: Item = .init(x: 1)!
let d: Item = .maybe!
let e: Item = .make()!
let f: Item? = .maybe!
let g: Item = .plain.next!
let h: Item = .plain.or(.some(.plain))!
let i: Item = .pass(.some(.plain))!
let j: Item = .pass(.maybe!)!
