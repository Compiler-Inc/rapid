func renderAll(_ n: Int) -> [String] {
    let seq = makeSequence(n)
    return seq.map { describeProducer(PairProducer(a: $0, b: $0 + 1)) }
}

func combinedOpaque() -> some Renderable {
    struct LocalCard: Renderable {
        let lines: [String]
        var rendered: String { lines.joined(separator: ";") }
    }
    return LocalCard(lines: renderAll(3))
}
