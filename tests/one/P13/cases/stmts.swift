func pick(_ a: Bool, _ b: Bool, _ x: Int, _ y: Int) -> Int {
    if a { return x } else if b { return y }
    guard a else { return y }
    return x
}
func loops(_ a: Bool, _ b: Bool) {
    outer: while a {
        repeat {
            if b { continue outer }
            if a { break }
            break outer
        } while b
    }
}
func sum(_ list: [Int], _ skip: Int) -> Int {
    var total = skip
    for n in list where n == skip {
        total = total + n
    }
    return total
}
func binding(_ a: Int?, _ b: Int?) -> Int? {
    if let a, let c = b { return a + c }
    while let d = a { return d }
    var later: Int?
    later = a
    return later
}
func value(_ a: Bool, _ x: Int, _ y: Int) -> Int? {
    let v = if a { x } else { y }
    return v
}
struct E: Error {}
func keep(_ e: any Error) {}
func risky(_ x: Int) throws -> Int { return x }
func catches(_ x: Int) -> Int { do {} catch {}
    do { return try risky(x) } catch { keep(error); return x }
}
func plain(_ x: Int) -> Int {
    do { return try risky(x) } catch { return x }
}
func hands(_ e: E) throws { throw e }
func defers(_ x: Int, _ e: E) -> Int { defer { keep(e) }; return x }
struct F {
    var n: Int
    init?(_ x: Int, _ a: Bool) {
        if a { return nil }
        self.n = x
    }
}
func system(_ x: Int, _ y: Int) -> Int {
    if #available(iOS 27.1, macOS 14, *) { return x }
    if #unavailable(iOS 28) { return x }
    if #available(somethingElse 3, *) { return x }
    return y
}
func implicit(_ x: Int) -> Int? { x }
func dropped(_ e: E) { keep(e) }
func lost(_ a: Bool) { while a { continue nowhere } }
