let i = 7, j = -3
let u8: UInt8 = 200, u16: UInt16 = 9, u32: UInt32 = 4, u64: UInt64 = 5, u: UInt = 6
let i8: Int8 = -1, i16: Int16 = 2, i32: Int32 = 3, i64: Int64 = 4
let d = 1.5, f: Float = 2.5
let t = true, n = false

let a01 = 1 + 2
let a02 = 1 + 2.5
let a03 = 2.5 + 1
let a04 = 1 / 2 * 3.0
let a05: UInt8 = 3 + 4
let a06: Double = 3 + 4
let a07: Float = 1 / 3
let a08: Int64 = 1 + 2 * 3 - 4
let a09 = i + j * 2 - 1
let a10 = (i + 1) * (j - 1)
let a11 = i % 3
let a12 = i / j
let a13 = d * 2
let a14 = 2 * d
let a15 = d / 3 + 1
let a16 = f * 2 + 0.5
let a17 = -i
let a18 = +i
let a19 = -d
let a20 = -5
let a21 = -2.5
let a22 = ~i
let a23 = ~u8
let a24 = u8 + 1
let a25 = 1 + u16
let a26 = u32 &+ 1
let a27 = i32 &* 3
let a28 = u64 &- 1
let a29 = i & 0xff
let a30 = u8 | 1
let a31 = i ^ j
let a32 = i << 2
let a33 = u8 >> 1
let a34 = i << u8
let a35 = u16 &<< 3
let a36 = u16 &>> u16
let a37 = 1 << 4
let a38: UInt32 = 1 << 4
let a39 = 1 << i
let a40 = i8 + i8
let a41 = (1 + 2) * 2.5
let a42 = 1 + 2 + 3 + 4 + 5 + 6 + 7 + 8 + 9 + 10
let a43 = 1 + 2 * 3.5 - 4 / 2
let a44 = d + 1 + 2 + 3
let a45 = 1 + 2 + d
let a46: Int = -(1 + 2)
let a47 = i - -1
let a48 = i64 * i64 + 1
let a49 = u - 1
let a50: Float = 2 * f - 1

let c01 = i < 3
let c02 = 3 < i
let c03 = i == j
let c04 = i != 0
let c05 = d >= 1
let c06 = 1 < 2
let c07 = 1 < 2.5
let c08 = u8 == 200
let c09 = i < i8
let c10 = u8 == i
let c11 = i64 > i32
let c12 = f <= 0.5
let c13 = i + 1 < j * 2
let c14 = t == n
let c15 = t != true
let c16 = i <= 9 && j > 0
let c17 = t || n
let c18 = !t
let c19 = !(i < 3) || t && !n
let c20 = i > 0 && i < 10 || d == 2
let c21 = u8 >= 1 + 2
let c22 = 1 + 1 == 2
let c23 = 0.1 + 0.2 == 0.3
let c24 = -1 < i
let c25 = i & 1 == 0
let c26 = u8 < i16
let c27 = 1 == 1.0
let c28 = true && false
let c29 = i8 != 4 && u != 4
let c30 = (i, d) == (7, 1.5)

func assign() {
    var v = 1, w = 2.0, x: UInt8 = 1, y: Float = 1
    v += 1
    v -= i
    v *= 2 + 3
    v /= 2
    v %= 5
    v <<= 2
    v >>= u8
    v &= 0xf
    v |= 1
    v ^= j
    v &+= 1
    w += 1
    w -= d * 2
    w *= 2
    w /= 3
    x += 1
    x &<<= 2
    y *= 0.5
    y += f
    v = v + 1
}
func generic<T: BinaryInteger>(_ a: T, _ b: T) -> T { return a + b * 2 - 1 }
func compare<T: Comparable>(_ a: T, _ b: T) -> Bool { return a < b }
func same<T: Equatable>(_ a: T, _ b: T) -> Bool { return a == b }
func real<T: FloatingPoint>(_ a: T) -> T { return -a / 2 + a * a }
func widths<A: BinaryInteger, B: BinaryInteger>(_ a: A, _ b: B) -> Bool { return a < b && a == b }
func shown() {
    print(i + 1, d, t, separator: ", ")
    print()
    print(1 + 2.5)
}
