final class Bag<T> { var xs: [T] = []; func each(_ f: (Int, T) throws -> Void) rethrows { var i = 0; for x in xs { try f(i, x); i += 1 } } }
@main struct M { static func main() { let b = Bag<String>(); b.xs = ["p", "q"]; b.each { i, x in let line = "\(i)\(x)"; print(line) } } }
