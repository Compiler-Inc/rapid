import Darwin
func many(_ a: Int, _ b: Double, _ c: String, _ d: Bool, _ e: UInt8, _ f: Float, _ g: [Int], _ h: Int64, _ i: Character, _ j: Int, _ k: Int, _ l: Int) -> Int { let s = a + j + k + l; sync(); return s + g.count }
func early(_ n: Int) -> Int { defer { let last = n; sync(); print("d", last) }; if n > 3 { let big = n * 2; sync(); return big }; let mid = n + 1; sync(); return mid }
@main struct M { static func main() { print(many(1, 2, "3", true, 5, 6, [7], 8, "9", 10, 11, 12)); print(early(5), early(1)) } }
