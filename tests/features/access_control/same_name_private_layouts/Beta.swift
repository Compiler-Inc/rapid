private struct Data {
    var tag: String
    var ok: Bool
    var ratio: Double
    var count: Int
}

private struct Run {
    var title: String
    var note: String
    var id: Int
}

fileprivate struct Slot {
    var score: Double
    var valid: Bool
    var low: Int
    var high: Int
}

fileprivate final class Box {
    var scale: Double
    var enabled: Bool
    var index: Int
    init(scale: Double, enabled: Bool, index: Int) {
        self.scale = scale
        self.enabled = enabled
        self.index = index
    }
}

fileprivate enum Packet {
    case text(String, Int)
    case triple(Int, Double, Bool)

    func describe() -> String {
        switch self {
        case .text(let s, let n): return "text(\(s),\(n))"
        case .triple(let i, let d, let b): return "triple(\(i),\(d),\(b))"
        }
    }
}

func betaSummary() -> String {
    let d = Data(tag: "beta", ok: false, ratio: 1.25, count: 5)
    let r = Run(title: "second", note: "done", id: 99)
    let s = Slot(score: 3.5, valid: true, low: 1, high: 8)
    let b = Box(scale: 0.75, enabled: true, index: 12)
    let p1 = Packet.text("hi", 2)
    let p2 = Packet.triple(6, 4.5, true)
    return "\(d.tag),\(d.ok),\(d.ratio),\(d.count)|\(r.title),\(r.note)#\(r.id)|\(s.score),\(s.valid),\(s.low)-\(s.high)|\(b.scale),\(b.enabled),\(b.index)|\(p1.describe()),\(p2.describe())"
}
