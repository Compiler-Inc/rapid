class Box<T> { var value: T;
init(_ v: T) { value = v }
func map<U>(_ f: (T) -> U) -> Box<U> { let r = f(value); return Box<U>(r) } }
@main struct M { static func main() { let b = Box(4); let c = b.map { n in let s = "n\(n)"; return s }; print(c.value) } }
