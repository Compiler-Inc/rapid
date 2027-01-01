final class Part: Named {
    let id: Int
    init(_ id: Int) { self.id = id; print("+\(id)") }
    deinit { print("-\(id)") }
}

protocol Named: AnyObject { var id: Int { get } }
protocol Numbered { var number: Int { get } }

struct Label: Numbered {
    let part: Part
    var number: Int { part.id }
}

@inline(never) func label(_ id: Int) -> any Numbered { Label(part: Part(id)) }
@inline(never) func pair() -> (Part, Part) { (Part(1), Part(2)) }
@inline(never) func beside<A, B>(_ a: A, _ b: B) -> (A, B, Part) { (a, b, Part(9)) }
@inline(never) func pass<T>(_ value: T) -> T { print("pass"); return value }
@inline(never) func show(_ a: Int, _ b: Int) { print("show", a, b) }
