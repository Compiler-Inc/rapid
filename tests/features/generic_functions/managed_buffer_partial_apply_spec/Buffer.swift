@usableFromInline
internal struct TableView {
    @usableFromInline
    final class Storage: ManagedBuffer<Int, UInt64> {
        @usableFromInline
        deinit {}
    }

    @usableFromInline
    internal struct Handle {
        @usableFromInline
        let header: UnsafeMutablePointer<Int>
        @usableFromInline
        let buckets: UnsafeMutablePointer<UInt64>
        @usableFromInline
        let readonly: Bool

        @inlinable
        internal init(header: UnsafeMutablePointer<Int>, buckets: UnsafeMutablePointer<UInt64>, readonly: Bool) {
            self.header = header
            self.buckets = buckets
            self.readonly = readonly
        }
    }

    @usableFromInline
    internal var storage: Storage

    @inlinable
    internal init(initial: Int) {
        let s = Storage.create(minimumCapacity: 2, makingHeaderWith: { _ in initial })
        s.withUnsafeMutablePointerToElements { elems in
            elems.initialize(repeating: 0, count: 2)
        }
        self.storage = unsafeDowncast(s, to: Storage.self)
    }

    @inlinable
    @inline(__always)
    internal func read<R>(_ body: (Handle) throws -> R) rethrows -> R {
        try storage.withUnsafeMutablePointers { header, elements in
            let handle = Handle(header: header, buckets: elements, readonly: true)
            return try body(handle)
        }
    }

    @inlinable
    @inline(__always)
    internal func update<R>(_ body: (Handle) throws -> R) rethrows -> R {
        try storage.withUnsafeMutablePointers { header, elements in
            let handle = Handle(header: header, buckets: elements, readonly: false)
            return try body(handle)
        }
    }

    @usableFromInline
    internal func duplicate() -> TableView {
        self.read { handle in
            let next = Storage.create(minimumCapacity: 2, makingHeaderWith: { _ in handle.header.pointee })
            next.withUnsafeMutablePointerToElements { elems in
                elems.initialize(from: handle.buckets, count: 2)
            }
            return TableView(storage: unsafeDowncast(next, to: Storage.self))
        }
    }

    @inlinable
    internal init(storage: Storage) {
        self.storage = storage
    }

    internal mutating func bump(_ delta: UInt64) {
        self.update { handle in
            handle.header.pointee += 1
            handle.buckets[0] &+= delta
        }
    }

    internal func snapshot() -> (Int, UInt64) {
        self.read { handle in
            (handle.header.pointee, handle.buckets[0])
        }
    }
}
