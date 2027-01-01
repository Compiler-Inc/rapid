protocol Measure {
    func size<T: Decodable>(_ type: T.Type) -> Int
}
struct Bits: Measure {
    func size<T: Decodable & SendableMetatype>(_ type: T.Type) -> Int {
        MemoryLayout<T>.size
    }
}
struct Both: Measure {
    func size<T: Decodable>(_ type: T.Type) -> Int { 1 }
    func size<T: Decodable & SendableMetatype>(_ type: T.Type) -> Int { 2 }
}
func check(_ m: any Measure) -> Int { m.size(Int32.self) }
print(check(Bits()), check(Both()))
