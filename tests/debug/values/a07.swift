struct Stack<Element> { var items: [Element] = [];
mutating func push(_ e: Element) { let n = items.count; items.append(e); print(n) }
mutating func pop() -> Element? { let last = items.popLast(); return last }
var top: Element? { items.last } }
@main struct M { static func main() { var s = Stack<String>(); s.push("a"); s.push("b"); let p = s.pop(); print(p ?? "-", s.top ?? "-") } }
