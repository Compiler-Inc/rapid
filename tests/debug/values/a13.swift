func change(_ a: inout Int, _ s: inout [String]) { let old = a; a = old + 1; s.append("n\(old)") }
@main struct M { static func main() { var a = 1; var s: [String] = []; change(&a, &s); print(a, s) } }
