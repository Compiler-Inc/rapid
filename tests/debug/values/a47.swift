func early(_ n: Int) -> Int { defer { let last = n; print("d", last) }; if n > 3 { let big = n * 2; return big }; guard n > 0 else { let neg = -n; return neg }; let mid = n + 1; return mid }
@main struct M { static func main() { print(early(5), early(-1), early(2)) } }
