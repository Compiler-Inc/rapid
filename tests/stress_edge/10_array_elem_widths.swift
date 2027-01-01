struct S1 { var a: UInt8 }
struct S3 { var a: UInt8; var b: UInt8; var c: UInt8 }
struct S24 { var a: Int64; var b: Int64; var c: Int64 }
struct S40 { var a: Int64; var b: Int64; var c: Int64; var d: Int64; var e: Int64 }

final class Tok {
    let id: Int
    init(_ id: Int) { self.id = id }
    deinit { destroyed += 1 }
}
var destroyed = 0

struct RefBox {
    var tag: Int
    var tok: Tok
}

func test() {
    var ab = [Bool](repeating: false, count: 10)
    for i in 0..<10 { ab[i] = (i % 3 == 0) }
    let ab2 = ab; ab[1] = true
    print("bool:\(ab.filter { $0 }.count),\(ab2.filter { $0 }.count)")

    var au8 = [UInt8](repeating: 0, count: 8)
    for i in 0..<8 { au8[i] = UInt8(i * 30) }
    print("u8:\(au8)")

    var ai16 = [Int16](repeating: 0, count: 6)
    for i in 0..<6 { ai16[i] = Int16(i * 1000 - 2500) }
    print("i16:\(ai16)")

    var ai32 = [Int32](repeating: 0, count: 5)
    for i in 0..<5 { ai32[i] = Int32(i * 100_000 - 200_000) }
    print("i32:\(ai32)")

    var af = [Float](repeating: 0, count: 4)
    var ad = [Double](repeating: 0, count: 4)
    for i in 0..<4 { af[i] = Float(i) * 1.5; ad[i] = Double(i) * 0.25 }
    print("f:\(af.reduce(0, +)) d:\(ad.reduce(0, +))")

    var s1 = [S1](repeating: S1(a: 0), count: 8)
    for i in 0..<8 { s1[i] = S1(a: UInt8(i &+ 5)) }
    let s1b = s1; s1[0].a = 200
    print("s1:\(s1[0].a),\(s1b[0].a),\(s1.reduce(0) { $0 + Int($1.a) })")

    var s3 = [S3](repeating: S3(a: 0, b: 0, c: 0), count: 6)
    for i in 0..<6 { s3[i] = S3(a: UInt8(i), b: UInt8(i + 1), c: UInt8(i + 2)) }
    let s3b = s3; s3[2].b = 99
    print("s3:\(s3[2].b),\(s3b[2].b),\(s3.reduce(0) { $0 + Int($1.a) + Int($1.b) + Int($1.c) })")

    var s24 = [S24](repeating: S24(a: 0, b: 0, c: 0), count: 5)
    for i in 0..<5 { s24[i] = S24(a: Int64(i), b: Int64(i * 10), c: Int64(i * 100)) }
    let s24b = s24; s24[3].c = -7
    print("s24:\(s24[3].c),\(s24b[3].c),\(s24.reduce(Int64(0)) { $0 + $1.a + $1.b + $1.c })")

    var s40 = [S40](repeating: S40(a: 0, b: 0, c: 0, d: 0, e: 0), count: 4)
    for i in 0..<4 { s40[i] = S40(a: Int64(i), b: Int64(i+1), c: Int64(i+2), d: Int64(i+3), e: Int64(i+4)) }
    let s40b = s40; s40[1].e = 555
    print("s40:\(s40[1].e),\(s40b[1].e),\(s40.reduce(Int64(0)) { $0 + $1.a + $1.e })")

    do {
        var refs: [RefBox] = [RefBox(tag: 1, tok: Tok(1)), RefBox(tag: 2, tok: Tok(2))]
        let refs2 = refs
        refs[0] = RefBox(tag: 3, tok: Tok(3))
        // Exact destruction moment of the overwritten element relative to the read of
        // `destroyed` inside interpolation is unspecified; assert post-scope count below.
        print("ref:\(refs[0].tok.id),\(refs2[0].tok.id)")
    }
    print("destroyed_after:\(destroyed)")
}

test()
