extension Graph {
    var first: Link.End? { links.first?.from }
    var middle: Int { links.indices.count / 2 }
    func ends() -> [Link.End.Payload] {
        var all: [Link.End.Payload] = []
        for link in links { all.append(link.from.payload); all.append(link.to.payload) }
        return all
    }
}
func starts<G: Graph>(_ g: G) -> Bool { g.links.isEmpty || g.links.first!.from.payload == g.ends().first! }
func size<G: Graph>(_ g: G) -> Int { Set(g.ends()).count + g.links.count }
