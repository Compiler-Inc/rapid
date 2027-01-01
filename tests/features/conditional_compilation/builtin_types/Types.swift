import Builtin

struct WidePair {
    var raw: Builtin.Int128

    init(low: UInt64, high: UInt64) {
        let lo = Builtin.zextOrBitCast_Int64_Int128(low._value)
        let hi = Builtin.zextOrBitCast_Int64_Int128(high._value)
        let shift = Builtin.zextOrBitCast_Int64_Int128(UInt64(64)._value)
        self.raw = Builtin.or_Int128(lo, Builtin.shl_Int128(hi, shift))
    }

    init(raw: Builtin.Int128) {
        self.raw = raw
    }

    var low: UInt64 {
        UInt64(Builtin.truncOrBitCast_Int128_Int64(raw))
    }

    var high: UInt64 {
        let shift = Builtin.zextOrBitCast_Int64_Int128(UInt64(64)._value)
        return UInt64(Builtin.truncOrBitCast_Int128_Int64(Builtin.lshr_Int128(raw, shift)))
    }
}

final class Token {
    let id: Int
    init(_ id: Int) { self.id = id }
}

func roundtripF16(_ x: Double) -> Double {
    let half: Builtin.FPIEEE16 = Builtin.fptrunc_FPIEEE64_FPIEEE16(x._value)
    return Double(Builtin.fpext_FPIEEE16_FPIEEE64(half))
}

func roundtripNative(_ t: Token) -> Int {
    let native: Builtin.NativeObject = Builtin.castToNativeObject(t)
    let back: Token = Builtin.castFromNativeObject(native)
    return back.id
}

func roundtripBridge(_ t: Token) -> Int {
    let zeroWord: Builtin.Word = Builtin.zeroInitializer()
    let bridged: Builtin.BridgeObject = Builtin.castToBridgeObject(t, zeroWord)
    let back: Token = Builtin.castReferenceFromBridgeObject(bridged)
    return back.id
}

func acceptAnyObject(_ o: Builtin.AnyObject) -> Bool {
    o is Token
}

func layoutReport() -> [Int] {
    [
        MemoryLayout<Builtin.Int128>.size,
        MemoryLayout<Builtin.Int128>.alignment,
        MemoryLayout<Builtin.FPIEEE16>.size,
        MemoryLayout<Builtin.FPIEEE16>.alignment,
        MemoryLayout<Builtin.NativeObject>.size,
        MemoryLayout<Builtin.BridgeObject>.size,
        MemoryLayout<Builtin.UnsafeValueBuffer>.size,
        MemoryLayout<Builtin.UnsafeValueBuffer>.alignment,
        MemoryLayout<Builtin.UnsafeValueBuffer?>.size,
        MemoryLayout<Builtin.Executor>.size,
        MemoryLayout<Builtin.Job>.size,
        MemoryLayout<Builtin.RawUnsafeContinuation>.size,
    ]
}

func wideBitOps(_ p: WidePair) -> [UInt64] {
    let z: Builtin.Int128 = Builtin.zeroInitializer()
    let zeroFlag: Builtin.Int1 = Builtin.zeroInitializer()
    let clz = WidePair(raw: Builtin.int_ctlz_Int128(p.raw, zeroFlag)).low
    let ctz = WidePair(raw: Builtin.int_cttz_Int128(p.raw, zeroFlag)).low
    let pop = WidePair(raw: Builtin.int_ctpop_Int128(p.raw)).low
    let swapped = WidePair(raw: Builtin.int_bswap_Int128(p.raw))
    let zClz = WidePair(raw: Builtin.int_ctlz_Int128(z, zeroFlag)).low
    let zCtz = WidePair(raw: Builtin.int_cttz_Int128(z, zeroFlag)).low
    return [clz, ctz, pop, swapped.low, swapped.high, zClz, zCtz]
}

func bufferTraits() -> [Bool] {
    [
        Bool(Builtin.ispod(Builtin.UnsafeValueBuffer.self)),
        Bool(Builtin.isbitwisetakable(Builtin.UnsafeValueBuffer.self)),
        Bool(Builtin.ispod(Builtin.Int128.self)),
        Bool(Builtin.isbitwisetakable(Builtin.Int128.self)),
    ]
}

func pointerRoundtrip128(_ low: UInt64, _ high: UInt64) -> (UInt64, UInt64) {
    let p = UnsafeMutablePointer<Builtin.Int128>.allocate(capacity: 1)
    defer { p.deallocate() }
    p.initialize(to: WidePair(low: low, high: high).raw)
    let readBack = WidePair(raw: p.pointee)
    return (readBack.low, readBack.high)
}
