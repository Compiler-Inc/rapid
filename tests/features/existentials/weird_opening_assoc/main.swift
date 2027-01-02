// Existential opening (any P -> <T: P>), associated types, P & Q, conditional conf
protocol Boxed {
    associatedtype Value: Comparable
    var val: Value { get }
    func doubled() -> Self
}
protocol Named {
    var name: String { get }
}

struct IntBox: Boxed, Named {
    let val: Int
    let name: String
    func doubled() -> IntBox { IntBox(val: val * 2, name: name + "!") }
}
struct StrBox: Boxed, Named {
    let val: String
    let name: String
    func doubled() -> StrBox { StrBox(val: val + val, name: name + "?") }
}

func openBox(_ b: any Boxed) -> String {
    func helper<T: Boxed>(_ x: T) -> String {
        let d = x.doubled()
        return "\(x.val)->\(d.val) cmp=\(d.val > x.val)"
    }
    return helper(b)
}

func openBoth(_ b: any Boxed & Named) -> String {
    func helper<T: Boxed & Named>(_ x: T) -> String {
        return "\(x.name):\(x.val):\(x.doubled().name)"
    }
    return helper(b)
}

func wrapArray<T: Boxed>(_ items: [T]) -> [any Boxed] {
    items.map { $0 as any Boxed }
}

let xs: [any Boxed & Named] = [IntBox(val: 5, name: "a"), StrBox(val: "hi", name: "b"), IntBox(val: -1, name: "c")]
for x in xs {
    print(openBox(x), "|", openBoth(x))
}
let ys = wrapArray([IntBox(val: 2, name: "q"), IntBox(val: 9, name: "r")])
print(ys.map { openBox($0) }.joined(separator: " ; "))
