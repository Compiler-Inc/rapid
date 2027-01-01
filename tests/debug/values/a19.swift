func pair() -> (name: String, age: Int) { let n = "Al"; let a = 30; return (n, a) }
@main struct M { static func main() { let (n, a) = pair(); let whole = pair(); print(n, a, whole.name, whole.1) } }
