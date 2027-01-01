struct Record {
    var a: Int
    var b: Double
    var small: Int8
    var name: String
    var c: Int
    var d: Double
    var ok: Bool
    var e: Int64
}

struct Block {
    var p = 11
    var q = 22
    var r = 33
    var s = 44
    var t = 55
    var u = -66
}

func makeRecord(seed: Int, name: String) -> Record {
    return Record(
        a: seed, b: Double(seed) + 0.25, small: -3, name: name,
        c: seed * 2, d: Double(seed) - 0.5, ok: seed > 5, e: Int64(seed) * -7
    )
}

func makeBlock(plus n: Int) -> Block {
    return Block(p: 11 + n, q: 22 + n, u: -66 - n)
}
