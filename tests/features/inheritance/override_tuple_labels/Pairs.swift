class BaseItem {
    let tag: String
    init(_ tag: String) { self.tag = tag }
}

class SubItem: BaseItem {}

class TupleBase {
    func strip(_ pair: (a: Int, b: Int)) -> Int { pair.a + pair.b }
    func add(_ pair: (Int, Int)) -> Int { pair.0 + pair.1 }
    func rename(_ pair: (x: Int, y: Int)) -> Int { pair.x * 10 + pair.y }
    func wide(_ pair: (a: SubItem, b: Int)) -> String { "\(pair.a.tag):\(pair.b)" }
    func produce() -> (first: Int, second: Int) { (1, 2) }
    func produceObj() -> (item: BaseItem, code: Int) { (BaseItem("b"), 0) }
    func nested(_ v: ((a: Int, b: Int), label: String)) -> String { "\(v.label):\(v.0.a + v.0.b)" }
    func optParam(_ pair: (a: Int, b: Int)) -> Int { pair.a - pair.b }
    var pair: (a: Int, b: Int) { (3, 4) }
}

class TupleSub: TupleBase {
    override func strip(_ pair: (Int, Int)) -> Int { pair.0 * pair.1 }
    override func add(_ pair: (a: Int, b: Int)) -> Int { pair.a * 100 + pair.b }
    override func rename(_ pair: (p: Int, q: Int)) -> Int { pair.p + pair.q }
    override func wide(_ pair: (BaseItem, Int)) -> String { "sub:\(pair.0.tag):\(pair.1)" }
    override func produce() -> (Int, Int) { (7, 8) }
    override func produceObj() -> (SubItem, Int) { (SubItem("s"), 9) }
    override func nested(_ v: ((Int, Int), String)) -> String { "sub:\(v.1):\(v.0.0 * v.0.1)" }
    override func optParam(_ pair: (Int, Int)?) -> Int {
        guard let p = pair else { return -1 }
        return p.0 + p.1
    }
    override var pair: (Int, Int) { (5, 6) }
}
