struct TrivHandle {
    let raw: OpaquePointer?
    let tag: Int

    borrowing func wrap() -> HandleBox {
        HandleBox(self)
    }
}

struct HandleBox {
    let handle: TrivHandle
    init(_ handle: TrivHandle) {
        self.handle = handle
    }
    init(copying handle: borrowing TrivHandle) {
        self.init(handle)
    }
}

struct TrivOptBox {
    let value: Int?
    init(_ value: Int?) { self.value = value }
}

enum TrivEnum {
    case none
    case code(Int)
}

struct EnumBox {
    let item: TrivEnum
    init(_ item: TrivEnum) { self.item = item }
}

struct IntBox {
    let n: Int
    init(_ n: Int) { self.n = n }
}

struct MixedGeneric<T> {
    let label: T
    let count: Int
    init(_ label: T, _ count: Int) {
        self.label = label
        self.count = count
    }
}

extension MixedGeneric where T == String {
    init(onlyCount n: Int) {
        self.label = "fixed"
        self.count = n
    }
}

func wrapInt(_ n: borrowing Int) -> IntBox { IntBox(n) }
func wrapOpt(_ n: borrowing Int?) -> TrivOptBox { TrivOptBox(n) }
func wrapEnum(_ e: borrowing TrivEnum) -> EnumBox { EnumBox(e) }
func wrapHandle(_ h: borrowing TrivHandle) -> HandleBox { HandleBox(h) }
func wrapHandleDeleg(_ h: borrowing TrivHandle) -> HandleBox { HandleBox(copying: h) }
func wrapMixed(_ label: String, _ count: borrowing Int) -> MixedGeneric<String> {
    MixedGeneric(label, count)
}
func wrapExt(_ count: borrowing Int) -> MixedGeneric<String> {
    MixedGeneric(onlyCount: count)
}
func wrapSelf(_ h: borrowing TrivHandle) -> HandleBox { h.wrap() }
