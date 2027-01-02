struct TextItem: Renderable {
    let text: String
    var rendered: String { "[\(text)]" }
}

struct PairProducer: Producer {
    let a: Int
    let b: Int
    func produce() -> some Renderable {
        TextItem(text: "\(a)+\(b)=\(a + b)")
    }
}

func makeSequence(_ n: Int) -> some Collection<Int> {
    (0..<n).map { $0 * 2 + 1 }
}
