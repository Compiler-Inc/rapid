func describe(_ record: Record, before: Int, after: Double) -> String {
    let head = "\(before) \(record.a) \(record.b) \(record.small) \(record.name)"
    let tail = "\(record.c) \(record.d) \(record.ok) \(record.e) \(after)"
    return head + " / " + tail
}

func merge(_ left: Record, _ right: Record) -> Record {
    var result = left
    result.name = left.name + "+" + right.name
    result.c = right.c
    result.e = left.e - right.e
    return result
}

func sum(_ block: Block, scale: Int) -> Int {
    return (block.p + block.q + block.r + block.s + block.t + block.u) * scale
}

func rotated(_ block: Block) -> Block {
    return Block(p: block.q, q: block.r, r: block.s, s: block.t, t: block.u, u: block.p)
}
