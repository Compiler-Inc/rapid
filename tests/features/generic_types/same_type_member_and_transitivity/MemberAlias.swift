/// Member type lookups on a generic parameter equated to a concrete type
/// resolve through the same-type requirement in scope.
struct ByteCell {
    var value: UInt8
}

protocol HasStore {
    associatedtype Store
}

extension Bool {
    struct CellRep: HasStore {
        typealias Store = ByteCell
        var storage: Store
    }
}

extension UnsafeMutablePointer where Pointee == Bool.CellRep {
    var cellPointer: UnsafeMutablePointer<Pointee.Store> {
        UnsafeMutableRawPointer(self).assumingMemoryBound(to: Pointee.Store.self)
    }
}

extension Bool.CellRep {
    static func readByte(at ptr: UnsafeMutablePointer<Bool.CellRep>) -> UInt8 {
        ptr.cellPointer.pointee.value
    }
}

struct HolderPtr<Pointee> {
    let tag: Int
}

struct PlainRep {
    typealias Store = ByteCell
}

extension HolderPtr where Pointee == PlainRep {
    var rebound: HolderPtr<Pointee.Store> {
        HolderPtr<Pointee.Store>(tag: tag + 1)
    }
}
