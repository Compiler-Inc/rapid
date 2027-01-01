typealias Table = [String: [Int]]
func sums(_ t: Table) -> [String: Int] { var out: [String: Int] = [:]; for (k, v) in t { let s = v.reduce(0) { acc, x in acc + x }; out[k] = s }; return out }
@main struct M { static func main() { print(sums(["a": [1, 2]])) } }
