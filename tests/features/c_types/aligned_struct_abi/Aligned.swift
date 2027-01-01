protocol AlignProto {
    func score() -> Int64
}

final class RefBox {
    var v: Int64
    init(_ v: Int64) { self.v = v }
}

@_alignment(16) struct A16_I64: AlignProto {
    var a: Int64
    func score() -> Int64 { a + 1 }
    func bumped() -> A16_I64 { A16_I64(a: a + 10) }
}

@_alignment(16) struct A16_2I64: AlignProto {
    var a: Int64
    var b: Int64
    func score() -> Int64 { a + b }
    func swapped() -> A16_2I64 { A16_2I64(a: b, b: a) }
}

@_alignment(16) struct A16_Bool: AlignProto {
    var b: Bool
    func score() -> Int64 { b ? 77 : 33 }
    func flipped() -> A16_Bool { A16_Bool(b: !b) }
}

@_alignment(16) struct A16_Ptr {
    var p: UnsafeRawPointer
    func id() -> A16_Ptr { self }
}

@_alignment(16) struct A16_C2: AlignProto {
    var c: RefBox
    var x: Int64
    func score() -> Int64 { c.v + x }
    func bump() -> A16_C2 { A16_C2(c: c, x: x + 5) }
}

@_alignment(16) struct A16_Empty {
    func id() -> A16_Empty { self }
}

@_alignment(16) struct A16_Tuple {
    var t: (UInt64, UInt64)
    func swap() -> A16_Tuple { A16_Tuple(t: (t.1, t.0)) }
}

@_alignment(16) struct A16_I8_Tail {
    var a: Int64
    var b: Int8
    func bump() -> A16_I8_Tail { A16_I8_Tail(a: a + 1, b: b &+ 2) }
}

@_alignment(16) struct A16_5I64 {
    var a: Int64; var b: Int64; var c: Int64; var d: Int64; var e: Int64
    func bump() -> A16_5I64 { A16_5I64(a: a + 1, b: b + 2, c: c + 3, d: d + 4, e: e + 5) }
}

@_alignment(8) struct A8_I8 {
    var a: Int8
    func bump() -> A8_I8 { A8_I8(a: a &+ 3) }
}

@_alignment(16) struct A16_GenFixed<T> {
    var x: Int64
    func bump() -> A16_GenFixed<T> { A16_GenFixed<T>(x: x + 9) }
}

struct OuterA16 {
    var tag: Int8
    var inner: A16_I64
}

struct OuterA16Tail {
    var x: A16_I8_Tail
    var y: Int8
}

func dynLayout<T>(_ t: T.Type) -> String {
    "\(MemoryLayout<T>.size)/\(MemoryLayout<T>.stride)/\(MemoryLayout<T>.alignment)"
}

func alignedLayouts() -> String {
    [
        dynLayout(A16_I64.self),
        dynLayout(A16_I64?.self),
        dynLayout(A16_2I64.self),
        dynLayout(A16_Bool.self),
        dynLayout(A16_Bool?.self),
        dynLayout(A16_Ptr.self),
        dynLayout(A16_Ptr?.self),
        dynLayout(A16_C2.self),
        dynLayout(A16_C2?.self),
        "\(MemoryLayout<A16_Empty>.size)/\(MemoryLayout<A16_Empty>.stride)",
        dynLayout(A16_I8_Tail.self),
        dynLayout(A16_5I64.self),
        dynLayout(A8_I8.self),
        dynLayout(OuterA16.self),
        dynLayout(OuterA16Tail.self),
    ].joined(separator: " ")
}

func boxAlignProto(_ x: A16_I64, _ y: A16_Bool, _ z: A16_C2) -> Int64 {
    let items: [any AlignProto] = [x, y, z]
    var total: Int64 = 0
    for item in items { total += item.score() }
    return total
}

func optAlignedBool(_ x: A16_Bool?) -> Int64 {
    guard let v = x else { return -1 }
    return v.b ? 1 : 0
}

func passAligned(_ a: A16_I64, _ b: A16_2I64, _ c: A16_5I64, _ d: A16_GenFixed<Int>) -> Int64 {
    let r1 = a.bumped()
    let r2 = b.swapped()
    let r3 = c.bump()
    let r4 = d.bump()
    return r1.a + r2.a * 10 + r2.b + r3.a + r3.e + r4.x
}
