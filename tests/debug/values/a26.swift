func shape(_ b: Bool) -> some Collection<Int> { let r = b ? 0..<3 : 0..<1; return r }
@main struct M { static func main() { let c = shape(true); print(c.count) } }
