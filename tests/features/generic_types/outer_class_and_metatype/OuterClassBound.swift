/// A nested type in an extension of a class-constrained library type
/// keeps the enclosing type's class requirement inside its members and extensions.
extension Unmanaged {
    struct Holder {
        let bits: Int
        static func roundTrip(_ bits: Int) -> Int {
            let ref: Unmanaged<Instance> = Unmanaged.fromOpaque(UnsafeRawPointer(bitPattern: bits)!)
            return Int(bitPattern: ref.toOpaque())
        }
    }
}

extension Unmanaged.Holder {
    static func decodeBits(_ bits: Int) -> Unmanaged<Instance> {
        Unmanaged.fromOpaque(UnsafeRawPointer(bitPattern: bits)!)
    }

    static func encodeBits(_ value: Unmanaged<Instance>) -> Int {
        Int(bitPattern: value.toOpaque())
    }
}
