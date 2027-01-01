func checkEqual<T: Equatable>(
    _ a: @autoclosure () throws -> T,
    _ b: @autoclosure () throws -> T
) -> Bool {
    guard let x = try? a(), let y = try? b() else { return false }
    return x == y
}

struct Box: Equatable {
    let value: Int
}

protocol BoxConvertible {
    init(box: Box)
}

extension Box: BoxConvertible {
    init(box: Box) { self = box }
}

struct Store {
    let raw: Box
    func get<T: BoxConvertible>(_ key: String) throws -> T {
        T(box: raw)
    }
    func get<T: BoxConvertible>(_ key: String) -> T? {
        T(box: raw)
    }
}

func optString() -> String? { "hi" }
func optInt() -> Int? { 2 }
func optNegInt() -> Int? { -2 }
func optBool() -> Bool? { true }
func optBytes() -> [UInt8]? { [65] }
func makeSet() -> Set<Int> { [1, 2] }
extension Collection where Element: Hashable {
    func dupes() -> [Element] {
        var counts: [Element: Int] = [:]
        for e in self { counts[e, default: 0] += 1 }
        return counts.filter { $0.value > 1 }.map { $0.key }
    }
}
func pick(_ bytes: [UInt8]) -> [Int8] { bytes.map { Int8($0) } }
func pick(_ bytes: [UInt8]) -> String { "00" }
