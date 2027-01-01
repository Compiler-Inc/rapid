struct Holder {
    @section("__DATA_CONST,__marks") @used
    private static let inside: Record = (0x74657374, 0, { out, _, _, _ in out.storeBytes(of: Holder.value(), as: Int.self); return true }, 3, 0)
    static func value() -> Int { [1, 2, 3].reduce(30, +) }

    enum Deeper {
        @section("__DATA_CONST,__marks") @used
        static let inside: Record = (0x74657374, 0, { _, _, _, _ in false }, 4, 0)
    }
}

extension Holder {
    @section("__DATA_CONST,__marks") @used
    fileprivate static let extended: Record = (0x74657374, 0, { out, _, _, _ in out.storeBytes(of: 55, as: Int.self); return true }, 5, 0)
}
