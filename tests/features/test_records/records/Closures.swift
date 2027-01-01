public typealias Record = (
    kind: UInt32, reserved: UInt32,
    read: @convention(c) (UnsafeMutableRawPointer, UnsafeRawPointer, UnsafeRawPointer?, UInt) -> CBool,
    context: UInt, more: UInt
)

@section("__DATA_CONST,__marks") @used
private nonisolated let first: Record = (0x74657374, 0, { out, _, _, _ in out.storeBytes(of: 11, as: Int.self); return true }, 0b1, 0)

@section("__DATA_CONST,__marks") @used
private let second: Record = (0x74657374, 0, { out, type, _, _ in
    let wanted = type.load(as: Int.self)
    out.storeBytes(of: wanted * 2, as: Int.self)
    return wanted > 0
}, 2, 0)
