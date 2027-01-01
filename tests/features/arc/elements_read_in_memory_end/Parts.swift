final class Part {
    let id: Int
    init(_ id: Int) { self.id = id; print("+\(id)") }
    deinit { print("-\(id)") }
}

protocol Numbered { var number: Int { get } }

struct Label: Numbered {
    let part: Part
    init(_ id: Int) { part = Part(id) }
    var number: Int { part.id }
}

@inline(never) func two() -> (any Numbered, any Numbered) { (Label(1), Label(2)) }
@inline(never) func three() -> (any Numbered, Part, any Numbered) { (Label(1), Part(2), Label(3)) }
@inline(never) func show(_ a: Int) { print("show", a) }
