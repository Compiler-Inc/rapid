import Darwin
struct Stack<Element> { var items: [Element] = []
mutating func push(_ e: Element) { let n = items.count; items.append(e); sync(); print(n) }
func peek() -> Element? { let last = items.last; sync(); return last } }
class Box<T> { var value: T
init(_ v: T) { value = v }
func map<U>(_ f: (T) -> U) -> U { let r = f(value); sync(); return r } }
@main struct M { static func main() { var s = Stack<String>(); s.push("a"); s.push("b"); print(s.peek() ?? "-"); let b = Box(4); let c = b.map { n in let s = "n\(n)"; sync(); return s }; print(c) } }
