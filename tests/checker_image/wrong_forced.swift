enum Hue { case red, blue }
struct Item {
    init() {}
    static let plain = Item()
}

let a: Hue = .some(.blue)!
let b: Hue = .none!
let c: Item = .init()!
let d: Item = .plain!
let e: Item? = .plain!
let f: Hue = .blue!
