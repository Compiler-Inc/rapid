final class Holder {
    let n: Int
    init(_ n: Int) { self.n = n }
}
final class Cache {
    var values: [Int: Holder] = [:]
    var extra: [Int: [String: String]] = [:]
    let label = "label"

    func entry(_ key: Int, make: (Int, String) -> (Holder, [String: String])) -> (Holder, [String: String]) {
        if let previous = values[key] {
            return (previous, extra[key] ?? [:])
        }
        let name = label
        let (value, attributes) = withoutActuallyEscaping(make, do: { $0(key, name) })
        values[key] = value
        extra[key] = attributes
        return (value, attributes)
    }
}
let c = Cache()
let (item, attributes) = c.entry(7) { (Holder($0), ["a": $1]) }
print(item.n, attributes["a"]!)
