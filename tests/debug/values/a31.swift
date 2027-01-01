func many(_ a: Int, _ b: Double, _ c: String, _ d: Bool, _ e: UInt8, _ f: Float, _ g: [Int], _ h: Int64, _ i: Character, _ j: Int, _ k: Int, _ l: Int) -> Int { let s = a + j + k + l; return s + g.count }
@main struct M { static func main() { print(many(1, 2, "3", true, 5, 6, [7], 8, "9", 10, 11, 12)) } }
