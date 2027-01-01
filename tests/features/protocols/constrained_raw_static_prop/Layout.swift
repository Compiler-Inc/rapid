protocol LayoutSpec {
    static var unitAlign: UInt32 { get }
}

protocol PrimitiveLayout: LayoutSpec {}

extension PrimitiveLayout {
    static var unitAlign: UInt32 { UInt32(MemoryLayout<Self>.alignment) }
}

extension LayoutSpec where Self: RawRepresentable, RawValue: LayoutSpec {
    static var unitAlign: UInt32 { RawValue.unitAlign }
}

extension UInt16: PrimitiveLayout {}
extension UInt32: PrimitiveLayout {}
extension UInt64: PrimitiveLayout {}

struct Record {
    struct Flags: OptionSet, LayoutSpec {
        let rawValue: UInt16
    }
    struct Tag: Equatable, RawRepresentable, LayoutSpec {
        let rawValue: UInt32
    }
    typealias Stamp = UInt64
    static let unitAlign: UInt32 = max(Tag.unitAlign, Stamp.unitAlign, Flags.unitAlign)
}
