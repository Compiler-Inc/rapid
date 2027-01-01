protocol TagBound {
    var tag: Int { get }
}

protocol WrapBase {
    associatedtype Inner
}

protocol WrapDerived: WrapBase {}

protocol RepCarrier {
    associatedtype Rep
}

final class RefBox<T: TagBound>: WrapDerived {
    typealias Inner = Int
    var payload: T
    init(_ payload: T) { self.payload = payload }
}

extension Optional: RepCarrier where Wrapped: WrapBase, Wrapped.Inner == Int {
    typealias Rep = Wrapped.Inner
}

struct Item: TagBound {
    let tag: Int
}

struct PtrSlot<T> {
    var ptr: UnsafeMutablePointer<T>?
    var code: Int
    init(_ code: Int) {
        self.ptr = nil
        self.code = code
    }
}

struct OuterBox<U: RepCarrier> {
    var inner: PtrSlot<U.Rep>
    init(_ code: Int) {
        self.inner = PtrSlot(code)
    }
}

final class Holder<T: TagBound> {
    var box: OuterBox<Optional<RefBox<T>>>
    var value: RefBox<T>
    init(_ value: T) {
        self.value = RefBox(value)
        self.box = OuterBox(42)
    }
}

func runOptionalAssocKey() -> String {
    let h = Holder(Item(tag: 7))
    let hasPtr = h.box.inner.ptr == nil ? "nil" : "set"
    return "\(h.value.payload.tag):\(h.box.inner.code):\(hasPtr)"
}
