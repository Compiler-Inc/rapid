import Builtin

func make128(_ low: UInt64, _ high: UInt64) -> Builtin.Int128 {
    let lo = Builtin.zextOrBitCast_Int64_Int128(low._value)
    let hi = Builtin.zextOrBitCast_Int64_Int128(high._value)
    let shift = Builtin.zextOrBitCast_Int64_Int128(UInt64(64)._value)
    return Builtin.or_Int128(lo, Builtin.shl_Int128(hi, shift))
}

func split128(_ v: Builtin.Int128) -> (UInt64, UInt64) {
    let shift = Builtin.zextOrBitCast_Int64_Int128(UInt64(64)._value)
    let lo = UInt64(Builtin.truncOrBitCast_Int128_Int64(v))
    let hi = UInt64(Builtin.truncOrBitCast_Int128_Int64(Builtin.lshr_Int128(v, shift)))
    return (lo, hi)
}

func testAtomics8() -> [UInt8] {
    var slot: Builtin.Int8 = Builtin.zeroInitializer()
    return withUnsafeMutablePointer(to: &slot) { ptr in
        let raw = ptr._rawValue
        Builtin.atomicstore_seqcst_Int8(raw, UInt8(0x0F)._value)
        let l1 = UInt8(Builtin.atomicload_seqcst_Int8(raw))
        let r1 = UInt8(Builtin.atomicrmw_nand_acqrel_Int8(raw, UInt8(0x33)._value))
        let l2 = UInt8(Builtin.atomicload_acquire_Int8(raw))
        let r2 = UInt8(Builtin.atomicrmw_add_monotonic_Int8(raw, UInt8(1)._value))
        let (old1, ok1) = Builtin.cmpxchg_seqcst_seqcst_Int8(raw, UInt8(0xFD)._value, UInt8(0x55)._value)
        let (old2, ok2) = Builtin.cmpxchg_acqrel_acquire_weak_Int8(raw, UInt8(0x00)._value, UInt8(0xAA)._value)
        let l3 = UInt8(Builtin.atomicload_unordered_Int8(raw))
        return [l1, r1, l2, r2, UInt8(old1), Bool(ok1) ? 1 : 0, UInt8(old2), Bool(ok2) ? 1 : 0, l3]
    }
}

func testAtomics16() -> [UInt16] {
    var slot: Builtin.Int16 = Builtin.zeroInitializer()
    return withUnsafeMutablePointer(to: &slot) { ptr in
        let raw = ptr._rawValue
        Builtin.atomicstore_release_Int16(raw, UInt16(0x00FF)._value)
        let r1 = UInt16(Builtin.atomicrmw_nand_seqcst_Int16(raw, UInt16(0x0F0F)._value))
        let l1 = UInt16(Builtin.atomicload_seqcst_Int16(raw))
        let r2 = UInt16(Builtin.atomicrmw_xor_acqrel_Int16(raw, UInt16(0xFFFF)._value))
        let l2 = UInt16(Builtin.atomicload_monotonic_Int16(raw))
        return [r1, l1, r2, l2]
    }
}

func testAtomics32() -> [Int32] {
    var slot: Builtin.Int32 = Builtin.zeroInitializer()
    return withUnsafeMutablePointer(to: &slot) { ptr in
        let raw = ptr._rawValue
        Builtin.atomicstore_seqcst_Int32(raw, Int32(10)._value)
        let r1 = Int32(Builtin.atomicrmw_sub_acqrel_Int32(raw, Int32(25)._value))
        let r2 = Int32(Builtin.atomicrmw_max_seqcst_Int32(raw, Int32(-5)._value))
        let r3 = Int32(Builtin.atomicrmw_min_seqcst_Int32(raw, Int32(-20)._value))
        let r4 = Int32(Builtin.atomicrmw_nand_seqcst_Int32(raw, Int32(0xFF)._value))
        let l1 = Int32(Builtin.atomicload_seqcst_Int32(raw))
        return [r1, r2, r3, r4, l1]
    }
}

func testAtomics64() -> [UInt64] {
    var slot: Builtin.Int64 = Builtin.zeroInitializer()
    return withUnsafeMutablePointer(to: &slot) { ptr in
        let raw = ptr._rawValue
        Builtin.atomicstore_unordered_Int64(raw, UInt64(0xF0F0)._value)
        let r1 = UInt64(Builtin.atomicrmw_and_acquire_Int64(raw, UInt64(0xFF00)._value))
        let r2 = UInt64(Builtin.atomicrmw_or_release_Int64(raw, UInt64(0x000F)._value))
        let r3 = UInt64(Builtin.atomicrmw_nand_seqcst_Int64(raw, UInt64(0xF00F)._value))
        let r4 = UInt64(Builtin.atomicrmw_xchg_acqrel_Int64(raw, UInt64(100)._value))
        let r5 = UInt64(Builtin.atomicrmw_umax_seqcst_Int64(raw, UInt64(250)._value))
        let r6 = UInt64(Builtin.atomicrmw_umin_seqcst_Int64(raw, UInt64(42)._value))
        let l1 = UInt64(Builtin.atomicload_seqcst_Int64(raw))
        return [r1, r2, r3, r4, r5, r6, l1]
    }
}

func testAtomics128() -> [UInt64] {
    var slot: Builtin.Int128 = Builtin.zeroInitializer()
    return withUnsafeMutablePointer(to: &slot) { ptr in
        let raw = ptr._rawValue
        let v1 = make128(0xFFFFFFFFFFFFFFFE, 1)
        Builtin.atomicstore_seqcst_Int128(raw, v1)
        let loaded = split128(Builtin.atomicload_seqcst_Int128(raw))

        let addedOld = split128(Builtin.atomicrmw_add_acqrel_Int128(raw, make128(5, 0)))
        let afterAdd = split128(Builtin.atomicload_acquire_Int128(raw))

        let subOld = split128(Builtin.atomicrmw_sub_release_Int128(raw, make128(4, 1)))
        let afterSub = split128(Builtin.atomicload_monotonic_Int128(raw))

        let (casOld1, casOk1) = Builtin.cmpxchg_seqcst_seqcst_Int128(raw, make128(afterSub.0, afterSub.1), make128(0x0F0F, 0x00FF))
        let casOld1Pair = split128(casOld1)

        let (casOld2, casOk2) = Builtin.cmpxchg_acqrel_acquire_weak_Int128(raw, make128(1, 2), make128(9, 9))
        let casOld2Pair = split128(casOld2)

        let nandOld = split128(Builtin.atomicrmw_nand_seqcst_Int128(raw, make128(0x00FF, 0x000F)))
        let afterNand = split128(Builtin.atomicload_seqcst_Int128(raw))

        let xchgOld = split128(Builtin.atomicrmw_xchg_seqcst_Int128(raw, make128(10, 0)))
        let umaxOld = split128(Builtin.atomicrmw_umax_seqcst_Int128(raw, make128(5, 2)))
        let uminOld = split128(Builtin.atomicrmw_umin_seqcst_Int128(raw, make128(20, 1)))
        let andOld = split128(Builtin.atomicrmw_and_acqrel_Int128(raw, make128(0xFF, 0xFF)))
        let orOld = split128(Builtin.atomicrmw_or_acqrel_Int128(raw, make128(0x100, 0x200)))
        let xorOld = split128(Builtin.atomicrmw_xor_acqrel_Int128(raw, make128(0x104, 0x201)))
        // Signed 128-bit min/max across negative and positive values
        _ = Builtin.atomicrmw_xchg_seqcst_Int128(raw, make128(UInt64.max, UInt64.max)) // -1
        let smaxOld = split128(Builtin.atomicrmw_max_seqcst_Int128(raw, make128(5, 0))) // max(-1, 5) = 5
        let sminOld = split128(Builtin.atomicrmw_min_seqcst_Int128(raw, make128(UInt64.max - 1, UInt64.max))) // min(5, -2) = -2
        let finalVal = split128(Builtin.atomicload_unordered_Int128(raw))

        return [
            loaded.0, loaded.1,
            addedOld.0, addedOld.1,
            afterAdd.0, afterAdd.1,
            subOld.0, subOld.1,
            afterSub.0, afterSub.1,
            casOld1Pair.0, casOld1Pair.1, Bool(casOk1) ? 1 : 0,
            casOld2Pair.0, casOld2Pair.1, Bool(casOk2) ? 1 : 0,
            nandOld.0, nandOld.1,
            afterNand.0, afterNand.1,
            xchgOld.0, xchgOld.1,
            umaxOld.0, umaxOld.1,
            uminOld.0, uminOld.1,
            andOld.0, andOld.1,
            orOld.0, orOld.1,
            xorOld.0, xorOld.1,
            smaxOld.0, smaxOld.1,
            sminOld.0, sminOld.1,
            finalVal.0, finalVal.1,
        ]
    }
}

func testAtomicsWordAndPtr() -> [Int] {
    var wordSlot: Builtin.Word = Builtin.zeroInitializer()
    let wordSum: [Int] = withUnsafeMutablePointer(to: &wordSlot) { ptr in
        let raw = ptr._rawValue
        let w10 = Builtin.truncOrBitCast_Int64_Word(Int64(10)._value)
        let w32 = Builtin.truncOrBitCast_Int64_Word(Int64(32)._value)
        let w42 = Builtin.truncOrBitCast_Int64_Word(Int64(42)._value)
        let w77 = Builtin.truncOrBitCast_Int64_Word(Int64(77)._value)
        Builtin.atomicstore_seqcst_Word(raw, w10)
        let old = Int(Int64(Builtin.zextOrBitCast_Word_Int64(Builtin.atomicrmw_add_acqrel_Word(raw, w32))))
        let (casOld, ok) = Builtin.cmpxchg_seqcst_seqcst_Word(raw, w42, w77)
        let after = Int(Int64(Builtin.zextOrBitCast_Word_Int64(Builtin.atomicload_acquire_Word(raw))))
        return [old, Int(Int64(Builtin.zextOrBitCast_Word_Int64(casOld))), Bool(ok) ? 1 : 0, after]
    }

    var a = 1
    var b = 2
    var ptrSlot: Builtin.RawPointer = Builtin.zeroInitializer()
    let ptrRes: [Int] = withUnsafeMutablePointer(to: &a) { pa in
        withUnsafeMutablePointer(to: &b) { pb in
            withUnsafeMutablePointer(to: &ptrSlot) { slot in
                let raw = slot._rawValue
                Builtin.atomicstore_seqcst_RawPointer(raw, pa._rawValue)
                let old1 = Builtin.atomicrmw_xchg_acqrel_RawPointer(raw, pb._rawValue)
                let (_, ok1) = Builtin.cmpxchg_seqcst_seqcst_RawPointer(raw, pb._rawValue, pa._rawValue)
                let cur = Builtin.atomicload_seqcst_RawPointer(raw)
                return [
                    Bool(Builtin.cmp_eq_RawPointer(old1, pa._rawValue)) ? 1 : 0,
                    Bool(ok1) ? 1 : 0,
                    Bool(Builtin.cmp_eq_RawPointer(cur, pa._rawValue)) ? 1 : 0,
                ]
            }
        }
    }
    return wordSum + ptrRes
}

func testFences() -> Int {
    Builtin.fence_acquire()
    Builtin.fence_release()
    Builtin.fence_acqrel()
    Builtin.fence_seqcst()
    Builtin.fence_acquire_singlethread()
    Builtin.fence_release_singlethread()
    Builtin.fence_acqrel_singlethread()
    Builtin.fence_seqcst_singlethread()
    return 8
}
