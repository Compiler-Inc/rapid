struct PtrBox<T: ~Copyable> {
    let ptr: UnsafePointer<T>
    init(_ ptr: UnsafePointer<T>) {
        self.ptr = ptr
    }
}

struct BufBox<T> {
    let buf: UnsafeBufferPointer<T>
    init(_ buf: UnsafeBufferPointer<T>) {
        self.buf = buf
    }
}

struct OptPtrBox<T> {
    let ptr: UnsafePointer<T>?
    init(_ ptr: UnsafePointer<T>?) {
        self.ptr = ptr
    }
}

struct PtrHolder<T> {
    let ptr: UnsafePointer<T>
}

struct HolderBox<T> {
    let holder: PtrHolder<T>
    init(_ holder: PtrHolder<T>) {
        self.holder = holder
    }
}

struct MetaBox<T> {
    let meta: T.Type
    init(_ meta: T.Type) {
        self.meta = meta
    }
}

enum Tag<T> {
    case empty
    case code(Int)
}

struct TagBox<T> {
    let tag: Tag<T>
    init(_ tag: Tag<T>) {
        self.tag = tag
    }
}

struct GenericPtrInit {
    let raw: UnsafeRawPointer
    init<T>(_ p: UnsafePointer<T>) {
        self.raw = UnsafeRawPointer(p)
    }
}

struct Token: ~Copyable {
    let value: Int
}

func wrapPtr<T: ~Copyable>(_ p: borrowing UnsafePointer<T>) -> PtrBox<T> { PtrBox(p) }
func wrapBuf<T>(_ b: borrowing UnsafeBufferPointer<T>) -> BufBox<T> { BufBox(b) }
func wrapOptPtr<T>(_ p: borrowing UnsafePointer<T>?) -> OptPtrBox<T> { OptPtrBox(p) }
func wrapHolder<T>(_ h: borrowing PtrHolder<T>) -> HolderBox<T> { HolderBox(h) }
func wrapMeta<T>(_ m: borrowing T.Type) -> MetaBox<T> { MetaBox(m) }
func wrapTag<T>(_ t: borrowing Tag<T>) -> TagBox<T> { TagBox(t) }
func wrapGenericInit(_ p: borrowing UnsafePointer<Int>) -> GenericPtrInit { GenericPtrInit(p) }
