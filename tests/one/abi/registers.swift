// These external entries capture physical registers before a prologue.
protocol Sample { func get() -> UInt64 }
extension UInt64: Sample { func get() -> UInt64 { self } }
struct Words { var lo, hi: UInt64 }
struct Tight { var a: UInt8; var b: UInt16; var c: UInt8 }
struct Three { var a, b, c: UInt8 }
struct Pair32 { var a, b: UInt32 }
struct Mixed { var a: UInt16; var b: Double; var c: UInt8 }
struct Large { var a, b, c, d, e: UInt64 }
enum Choice { case first(UInt64), second(Double) }
final class Token {
    @_silgen_name("pin_object") func record(_ expected: UInt64)
}
struct Plain {
    var a, b: UInt64
    @_silgen_name("pin_plain") func record(_ tag: UInt64)
    @_silgen_name("pin_modify") mutating func update(_ tag: UInt64)
}

@_silgen_name("pin_small")
func pin_small(_ p0: UInt64, _ p1: UInt64, _ p2: UInt64, _ p3: UInt64, _ p4: UInt64, _ p5: UInt64, _ p6: UInt64, _ p7: UInt64, _ p8: UInt8, _ p9: UInt8, _ p10: UInt16, _ p11: UInt8, _ p12: UInt32, _ p13: Bool, _ p14: UInt64, _ p15: UInt8)
@_silgen_name("pin_text")
func pin_text(_ p0: UInt64, _ p1: UInt64, _ p2: UInt64, _ p3: UInt64, _ p4: UInt64, _ p5: UInt64, _ p6: UInt64, _ p7: String, _ p8: UInt64, _ p9: UInt64, _ p10: UInt64)
@_silgen_name("pin_pair")
func pin_pair(_ p0: UInt64, _ p1: UInt64, _ p2: UInt64, _ p3: UInt64, _ p4: UInt64, _ p5: UInt64, _ p6: UInt64, _ p7: Words, _ p8: UInt16)
@_silgen_name("pin_wide")
func pin_wide(_ p0: UInt64, _ p1: UInt64, _ p2: UInt64, _ p3: UInt64, _ p4: UInt64, _ p5: UInt64, _ p6: UInt64, _ p7: UInt128, _ p8: UInt8, _ p9: UInt128)
@_silgen_name("pin_wideReg")
func pin_wideReg(_ p0: UInt64, _ p1: UInt128, _ p2: UInt64)
@_silgen_name("pin_mixed")
func pin_mixed(_ p0: Tight, _ p1: Pair32, _ p2: Mixed, _ p3: UInt64)
@_silgen_name("pin_float")
func pin_float(_ p0: UInt64, _ p1: UInt64, _ p2: UInt64, _ p3: UInt64, _ p4: UInt64, _ p5: UInt64, _ p6: UInt64, _ p7: UInt64, _ p8: Double, _ p9: Double, _ p10: Double, _ p11: Double, _ p12: Double, _ p13: Double, _ p14: Double, _ p15: Double, _ p16: Float, _ p17: Float16, _ p18: Double, _ p19: Float, _ p20: UInt8)
@_silgen_name("pin_vector")
func pin_vector(_ p0: SIMD4<Float>, _ p1: SIMD4<Float>, _ p2: SIMD4<Float>, _ p3: SIMD4<Float>, _ p4: SIMD4<Float>, _ p5: SIMD4<Float>, _ p6: SIMD4<Float>, _ p7: SIMD4<Float>, _ p8: SIMD4<Float>, _ p9: SIMD2<Float>, _ p10: SIMD4<Float>)
@_silgen_name("pin_optional")
func pin_optional(_ p0: UInt8?, _ p1: Int?, _ p2: Double?, _ p3: Three?, _ p4: Choice, _ p5: UInt8?)
@_silgen_name("pin_indirect")
func pin_indirect(_ p0: Large, _ p1: Any, _ p2: any Sample, _ p3: UInt8)
@_silgen_name("pin_tuple")
func pin_tuple(_ p0: (UInt8, UInt8, UInt8), _ p1: (UInt64, UInt64, UInt64, UInt64, UInt64), _ p2: UInt64)
@_silgen_name("pin_meta")
func pin_meta(_ p0: UInt8.Type, _ p1: UInt8.Type?, _ p2: UInt8.Type?, _ p3: Token.Type, _ p4: UInt64)
@_silgen_name("pin_inoutArg")
func pin_inoutArg(_ p0: inout UInt64, _ p1: UInt64)
@_silgen_name("pin_sret")
func pin_sret(_ p0: UInt64, _ p1: UInt64) -> Large
@_silgen_name("pin_finish") func finish()

@main
enum Exercise {
    static func main() {
        let text = "sample"
        let words = unsafeBitCast(text, to: (UInt64, UInt64).self)
        let big = (UInt128(0x1234) << 64) | 0x5678
        let v = SIMD4<Float>(1, 2, 3, 4)
        let meta = unsafeBitCast(Token.self, to: UInt64.self)
        var number: UInt64 = 0x42
        pin_small(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 0x1213, 14, 0xaabbccdd, true, 0x16171819, 20)
        pin_text(1, 2, 3, 4, 5, 6, 7, text, 0x48, words.0, words.1)
        pin_pair(1, 2, 3, 4, 5, 6, 7, Words(lo: 0x0a, hi: 0x0b), 0x0c)
        pin_wide(1, 2, 3, 4, 5, 6, 7, big, 0x15, big + 1)
        pin_wideReg(1, big, 4)
        pin_mixed(Tight(a: 0x21, b: 0x22, c: 0x23), Pair32(a: 0x11111111, b: 0x22222222), Mixed(a: 0x33, b: 3.25, c: 0x41), 0x50)
        pin_float(1, 2, 3, 4, 5, 6, 7, 8, 1, 2, 3, 4, 5, 6, 7, 8, 1.5, 2.5, 3.5, 4.5, 0x81)
        pin_vector(v, v, v, v, v, v, v, v, v, SIMD2(5, 6), v)
        pin_optional(nil, 17, 3.5, Three(a: 1, b: 2, c: 3), .first(7), 99)
        pin_indirect(Large(a: 9, b: 8, c: 7, d: 6, e: 5), UInt64(0x127), UInt64(0x82), 0x39)
        pin_tuple((0x91, 0x92, 0x93), (0x94, 0x95, 0x96, 0x97, 0x98), 0x99)
        pin_meta(UInt8.self, nil, UInt8.self, Token.self, meta)
        pin_inoutArg(&number, 0x67)
        let out = pin_sret(9, 10)
        precondition(out.a == 10 && out.e == 50 && number == 0x67)
        let token = Token()
        token.record(UInt64(UInt(bitPattern: Unmanaged.passUnretained(token).toOpaque())))
        var plain = Plain(a: 2, b: 3)
        plain.record(1)
        plain.update(4)
        precondition(plain.a == 4)
        // Generic storage reabstracts both types, unlike the direct pin_meta arguments.
        precondition(MemoryLayout<UInt8.Type>.size == 8 && MemoryLayout<UInt8.Type?>.size == 8)
        finish()
    }
}
