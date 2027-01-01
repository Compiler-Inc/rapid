func swapped<T>(_ a: T, _ b: T) -> (T, T) { let first = b; var second = a; second = a; return (first, second) }
@main struct M { static func main() { let r = swapped(1, 2); print(r); print(swapped("a", "b")) } }
