/* Reverse-order multi-file nested extension chain and typealias extensions. */

extension Root.Mid.Leaf {
    func leafValue() -> Int { value + 1 }
}

extension RootAlias {
    func rootTag() -> Int { 7 }
}

extension MidLeafAlias {
    func doubled() -> Int { value * 2 }
}

extension BoxAlias {
    func boxed() -> T { item }
}

extension Metric {
    func tripled() -> Int { amount * 3 }
}
