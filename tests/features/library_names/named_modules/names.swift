struct Int8 { var text = "own" }
func max(_ a: Int, _ b: Int) -> Int { -1 }
func abs(_ a: Int) -> Int { 1000 }
let limit = 5
struct Box {
    let limit = 7
    func max(_ a: Int, _ b: Int) -> Int { -2 }
    func all() -> String {
        "\(self.max(1, 2)) \(M::max(1, 2)) \(Swift::max(1, 2)) \(M::limit) \(limit)"
    }
}
func types() -> String {
    let a = M::Int8()
    let b: Swift::Int8 = 5
    let c = Swift::Int8.max
    let d: [Swift::String: Swift::Int] = ["a": 1]
    return "\(a.text) \(b) \(c) \(d) \(type(of: b)) \(type(of: a))"
}
func calls() -> String {
    let x = Swift::abs(-4), y = M::abs(-4), z = abs(-4)
    Swift::print("printed", Swift::min(3, 2))
    return "\(x) \(y) \(z)"
}
