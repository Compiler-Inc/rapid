@inline(never) func id<T>(_ x: T) -> T { x }

func testNarrow() {
    var s8: Int8 = id(120)
    s8 = s8 &+ id(20)
    let s8b = id(Int8.min) &- id(1)
    let s8c = id(Int8.min) &* id(-1)
    print("i8:\(s8),\(s8b),\(s8c)")

    var s16: Int16 = id(32760)
    s16 = s16 &+ id(16)
    let s16b = id(Int16.min) &- id(1)
    let s16c = id(Int16(200)) &* id(Int16(200))
    print("i16:\(s16),\(s16b),\(s16c)")

    var s32: Int32 = id(Int32.max)
    s32 = s32 &+ id(5)
    let s32b = id(Int32.min) &- id(1)
    let s32c = id(Int32.min) &* id(-1)
    print("i32:\(s32),\(s32b),\(s32c)")

    var s64: Int64 = id(Int64.max)
    s64 = s64 &+ id(1)
    let s64b = id(Int64.min) &- id(1)
    let s64c = id(Int64.min) &* id(-1)
    print("i64:\(s64),\(s64b),\(s64c)")

    let u8a = id(UInt8(250)) &+ id(UInt8(10))
    let u8b = id(UInt8(3)) &- id(UInt8(10))
    let u8c = id(UInt8(20)) &* id(UInt8(20))
    print("u8:\(u8a),\(u8b),\(u8c)")

    let u16a = id(UInt16.max) &+ id(UInt16(3))
    let u16b = id(UInt16(0)) &- id(UInt16(5))
    let u16c = id(UInt16(300)) &* id(UInt16(300))
    print("u16:\(u16a),\(u16b),\(u16c)")

    let u32a = id(UInt32.max) &+ id(UInt32(7))
    let u32b = id(UInt32(0)) &- id(UInt32(9))
    let u32c = id(UInt32(0x10001)) &* id(UInt32(0x10001))
    print("u32:\(u32a),\(u32b),\(u32c)")

    let u64a = id(UInt64.max) &+ id(UInt64(1))
    let u64b = id(UInt64(0)) &- id(UInt64(1))
    let u64c = id(UInt64(0x100000001)) &* id(UInt64(0x100000001))
    print("u64:\(u64a),\(u64b),\(u64c)")

    // Sign extension & truncation
    let neg: Int64 = id(-259)
    let t8 = Int8(truncatingIfNeeded: neg)
    let tu8 = UInt8(truncatingIfNeeded: neg)
    let t16 = Int16(truncatingIfNeeded: neg)
    let tu32 = UInt32(truncatingIfNeeded: neg)
    print("trunc:\(t8),\(tu8),\(t16),\(tu32)")
}

testNarrow()
