var rep = Bool.CellRep(storage: ByteCell(value: 7))
let b = withUnsafeMutablePointer(to: &rep) { Bool.CellRep.readByte(at: $0) }
let h = HolderPtr<PlainRep>(tag: 10).rebound
print(b, h.tag)

let s1 = OptionalRawSlot<Code>(.beta)
let s2 = OptionalRawSlot<Code>(nil)
print(s1.load().map(\.rawValue) ?? -1, s2.load() == nil)
