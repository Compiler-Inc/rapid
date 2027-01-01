// Every type T... of the module has a twin U... here with the same members. Both value witness tables must agree:
// what one table stores as an empty case, the other must read back, and no byte outside the value may change.
struct U1: Equatable { var a: UInt8 }
struct U2 { var a: UInt8; var b: UInt8 }
struct U3 { var a: UInt8; var b: UInt8; var c: UInt8 }
struct UI32 { var a: Int32 }
struct UI16 { var a: Int16 }
struct UI { var a: Int; var b: Int }
struct UID { var a: Int; var b: Int32 }
struct UB { var a: Bool }
struct UIB { var a: Int; var b: Bool }
struct UBB { var a: Bool; var b: Bool }
struct US { var a: String }
struct UIS { var n: Int; var a: String }
enum UP { case a, b, c }
enum UQ { case a, b }
enum UPI { case i(Int), d(Double), none }
enum UPS { case s(String), i(Int), n, m }
struct UBig { var f0: Int = 0; var f1: Int = 1; var f2: Int = 2; var f3: Int = 3; var f4: Int = 4; var f5: Int = 5; var f6: Int = 6; var f7: Int = 7; var f8: Int = 8; var f9: Int = 9; var f10: Int = 10; var f11: Int = 11; var f12: Int = 12; var f13: Int = 13; var f14: Int = 14; var f15: Int = 15 }
struct UBig2 { var a: UBig; var b: UBig }
struct UBig3 { var a: UBig2; var b: Bool }
struct UBig4 { var a: UBig2; var b: String }
enum UE { case a(UBig2), b(UBig2), none }

typealias Get = @convention(c) (UnsafeRawPointer, UInt32, UnsafeRawPointer) -> UInt32
typealias Store = @convention(c) (UnsafeMutableRawPointer, UInt32, UInt32, UnsafeRawPointer) -> Void

struct Witness {
    let meta: UnsafeRawPointer, table: UnsafeRawPointer
    init(_ t: Any.Type) {
        meta = unsafeBitCast(t, to: UnsafeRawPointer.self)
        table = meta.load(fromByteOffset: -8, as: UnsafeRawPointer.self)
    }
    var size: Int { table.load(fromByteOffset: 0x40, as: Int.self) }
    var stride: Int { table.load(fromByteOffset: 0x48, as: Int.self) }
    var flags: UInt32 { table.load(fromByteOffset: 0x50, as: UInt32.self) }
    var extra: UInt32 { table.load(fromByteOffset: 0x54, as: UInt32.self) }
    func get(_ p: UnsafeRawPointer, _ n: UInt32) -> UInt32 {
        table.load(fromByteOffset: 0x30, as: Get.self)(p, n, meta)
    }
    func store(_ p: UnsafeMutableRawPointer, _ c: UInt32, _ n: UInt32) {
        table.load(fromByteOffset: 0x38, as: Store.self)(p, c, n, meta)
    }
}

/// The bytes that hold the extra tag, by the rule of the runtime.
func tagBytes(_ size: Int, _ extraCases: UInt32) -> Int {
    if extraCases == 0 { return 0 }
    let tags = size >= 4 ? 2 : 1 + (UInt64(extraCases) + (1 << UInt64(size * 8)) - 1) >> UInt64(size * 8)
    return tags < 256 ? 1 : (tags < 65536 ? 2 : 4)
}

func check<T, U>(_ name: String, _ t: T, _ u: U) {
    let a = Witness(T.self), b = Witness(U.self)
    print(name, a.size, a.stride, a.extra, a.flags & 0xff, a.flags & 0x10000 != 0)
    if a.size != b.size || a.stride != b.stride || a.extra != b.extra || a.flags != b.flags {
        print("  table differs", b.size, b.stride, b.extra, a.flags, b.flags)
        return
    }
    var counts: [UInt32] = [1, 2, 3, 200, 254, 255, 256, 257, 300, 65534, 65535, 65536, 70000]
    for d: UInt32 in [0, 1, 2, 254, 255, 256, 65534, 65535, 65536, 70000] where a.extra < 0x7000_0000 { counts.append(a.extra + d) }
    if a.extra > 1 { counts.append(a.extra - 1) }
    var bad = 0
    let buf = UnsafeMutableRawPointer.allocate(byteCount: a.size + 64, alignment: 16)
    for n in counts where n > 0 {
        for c in Set([0, 1, 2, n / 2, n - 1, n, min(n, a.extra), min(n, a.extra &+ 1)]) where c <= n {
            for way in 0..<4 {
                for i in 0..<(a.size + 64) { buf.storeBytes(of: 0xA5, toByteOffset: i, as: UInt8.self) }
                let p = buf + 32
                if way < 2 { p.initializeMemory(as: T.self, repeating: t, count: 1) } else { p.initializeMemory(as: U.self, repeating: u, count: 1) }
                (way & 1 == 0 ? a : b).store(p, c, n)
                let x = a.get(p, n), y = b.get(p, n)
                if x != c || y != c {
                    bad += 1
                    if bad < 4 { print("  store", way & 1, "case", c, "of", n, "reads", x, y) }
                }
                let end = 32 + a.size + (n > a.extra ? tagBytes(a.size, n - a.extra) : 0)
                for i in 0..<(a.size + 64) where i < 32 || i >= end {
                    if buf.load(fromByteOffset: i, as: UInt8.self) != 0xA5 {
                        bad += 1
                        if bad < 4 { print("  store", way & 1, "case", c, "of", n, "changes byte", i - 32) }
                        break
                    }
                }
            }
        }
    }
    print("  bad", bad)
}

func optionals<T>(_ name: String, _ t: T) {
    var v: [T?] = [t, nil, t]
    v[1] = v[0]
    v[0] = nil
    var w: [T??] = [.some(nil), nil, .some(t)]
    w.append(contentsOf: w)
    print(name, v.map { $0 == nil }, w.map { $0 == nil }, MemoryLayout<T?>.size, MemoryLayout<T???>.size)
    if let x = v[1] { print("  ", x) }
}

check("T1", T1(a: 7), U1(a: 7))
check("T2", T2(a: 7, b: 9), U2(a: 7, b: 9))
check("T3", T3(a: 7, b: 9, c: 11), U3(a: 7, b: 9, c: 11))
check("TI32", TI32(a: 7), UI32(a: 7))
check("TI16", TI16(a: 7), UI16(a: 7))
check("TI", TI(a: 7, b: 8), UI(a: 7, b: 8))
check("TID", TID(a: 7, b: 8), UID(a: 7, b: 8))
check("TB", TB(a: true), UB(a: true))
check("TIB", TIB(a: 3, b: false), UIB(a: 3, b: false))
check("TBB", TBB(a: true, b: false), UBB(a: true, b: false))
check("TS", TS(a: "abc"), US(a: "abc"))
check("TIS", TIS(n: 4, a: "a string that is too long to be stored inline"), UIS(n: 4, a: "a string that is too long to be stored inline"))
check("TP", TP.b, UP.b)
check("TQ", TQ.b, UQ.b)
check("TPI", TPI.d(2.5), UPI.d(2.5))
check("TPS", TPS.m, UPS.m)
check("TBig", TBig(), UBig())
check("TBig2", TBig2(a: TBig(), b: TBig()), UBig2(a: UBig(), b: UBig()))
check("TBig3", TBig3(a: TBig2(a: TBig(), b: TBig()), b: true), UBig3(a: UBig2(a: UBig(), b: UBig()), b: true))
check("TBig4", TBig4(a: TBig2(a: TBig(), b: TBig()), b: "xyz"), UBig4(a: UBig2(a: UBig(), b: UBig()), b: "xyz"))
check("TE", TE.b(TBig2(a: TBig(), b: TBig())), UE.b(UBig2(a: UBig(), b: UBig())))
optionals("T1", T1(a: 7))
optionals("T2", T2(a: 7, b: 9))
optionals("T3", T3(a: 7, b: 9, c: 11))
optionals("TI32", TI32(a: 7))
optionals("TI16", TI16(a: 7))
optionals("TI", TI(a: 7, b: 8))
optionals("TID", TID(a: 7, b: 8))
optionals("TB", TB(a: true))
optionals("TIB", TIB(a: 3, b: false))
optionals("TBB", TBB(a: true, b: false))
optionals("TS", TS(a: "abc"))
optionals("TIS", TIS(n: 4, a: "a string that is too long to be stored inline"))
optionals("TP", TP.b)
optionals("TQ", TQ.b)
optionals("TPI", TPI.d(2.5))
optionals("TPS", TPS.m)
optionals("TBig", TBig())
optionals("TBig2", TBig2(a: TBig(), b: TBig()))
optionals("TBig3", TBig3(a: TBig2(a: TBig(), b: TBig()), b: true))
optionals("TBig4", TBig4(a: TBig2(a: TBig(), b: TBig()), b: "xyz"))
optionals("TE", TE.b(TBig2(a: TBig(), b: TBig())))
