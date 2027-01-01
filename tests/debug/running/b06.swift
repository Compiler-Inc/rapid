import Darwin
func swapped<T, U>(_ a: T, _ b: U, _ c: [T]) -> (U, T) { let first = b; var second = a; second = a; sync(); return (first, second) }
@main struct M { static func main() { let r = swapped(1, "u", [4]); print(r); print(swapped("a", 2.5, [])) } }
