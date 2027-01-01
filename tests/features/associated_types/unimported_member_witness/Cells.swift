protocol CellStorage {
    associatedtype Value
    init(_ value: Value)
    func unwrap() -> Value
}

protocol CellValue {
    associatedtype AtomicRepresentation: CellStorage where AtomicRepresentation.Value == Self
}

extension Bool: CellValue {
    public struct AtomicRepresentation: CellStorage {
        public typealias Value = Bool
        public var raw: Int8
        public init(_ value: Bool) { self.raw = value ? 1 : 0 }
        public func unwrap() -> Bool { raw != 0 }
    }
}

extension Int8: CellValue {
    public struct AtomicRepresentation: CellStorage {
        public typealias Value = Int8
        public var raw: Int8
        public init(_ value: Int8) { self.raw = value }
        public func unwrap() -> Int8 { raw }
    }
}

extension UnsafeMutablePointer where Pointee == Bool.AtomicRepresentation {
    var rawSlot: UnsafeMutablePointer<Int8> {
        UnsafeMutableRawPointer(self).assumingMemoryBound(to: Int8.self)
    }
}

extension UnsafeMutablePointer where Pointee == Int8.AtomicRepresentation {
    var rawSlot: UnsafeMutablePointer<Int8> {
        UnsafeMutableRawPointer(self).assumingMemoryBound(to: Int8.self)
    }
}

func readCell(_ p: UnsafeMutablePointer<Bool.AtomicRepresentation>) -> Bool {
    p.rawSlot.pointee != 0
}

func readCell(_ p: UnsafeMutablePointer<Int8.AtomicRepresentation>) -> Int8 {
    p.rawSlot.pointee
}
