protocol Marker {
    static var tag: String { get }
}

struct Widget: Marker {
    static let tag = "widget"
}

class Gadget: Marker {
    class var tag: String { "gadget" }
}

typealias BareMarker = Marker
typealias ExistMarker = any Marker
typealias MarkerMeta = Marker.Type

func rawTypeBits(_ t: Any.Type) -> UInt64 {
    unsafeBitCast(t, to: UInt64.self)
}

func recoverForce(_ bits: UInt64) -> any Marker.Type {
    unsafeBitCast(bits, to: Any.Type.self) as! any Marker.Type
}

func recoverOptional(_ bits: UInt64) -> (any Marker.Type)? {
    unsafeBitCast(bits, to: Any.Type.self) as? any Marker.Type
}

func recoverAny(_ bits: UInt64) -> Any.Type {
    unsafeBitCast(bits, to: Any.Type.self)
}

func recoverAnyObject(_ bits: UInt64) -> AnyObject.Type {
    unsafeBitCast(bits, to: AnyObject.Type.self)
}

func sizeOf<T>(_ t: T.Type) -> Int {
    MemoryLayout<T>.size
}

func describe<T>(_ label: String, _ value: T) {
    print(label, String(reflecting: T.self))
}
