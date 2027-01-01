struct Doc: Sendable { var title: String; var parts: [Probe]; var note: String? }
func grow(_ d: inout Doc, _ i: Int) async { d.parts.append(Probe(i)); await Task.yield(); d.title += "\(i)"; if i == 2 { d.note = d.title } }
func eat(_ d: consuming Doc) async -> Int { await Task.yield(); return d.parts.count }
func find(_ d: Doc, _ i: Int) async throws -> Probe { for p in d.parts { await Task.yield(); if p.id == i { return p } }; throw CancellationError() }
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        var d = Doc(title: "a", parts: [], note: nil)
        for i in 0..<5 { await grow(&d, i) }
        if d.title != "a01234" || d.note != "a012" || d.parts.count != 5 { bad += 1 }
        var list = [d, d]
        await grow(&list[1], 9)
        if list[0].parts.count != 5 || list[1].parts.last?.id != 9 { bad += 1 }
        let hit = try? await find(d, 3), miss = try? await find(d, 33)
        if hit?.id != 3 || miss != nil { bad += 1 }
        if await eat(d) != 5 { bad += 1 }
        var opt: Doc? = list[1]
        await grow(&opt!, 1)
        if opt?.parts.count != 7 { bad += 1 }
        let name = await { () async -> String in await Task.yield(); return list[0].title }()
        if name != "a01234" { bad += 1 }
    }
    return "bad \(bad)"
}
