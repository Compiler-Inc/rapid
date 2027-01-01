final class Part {
    let id: Int
    init(_ id: Int) { self.id = id; print("+\(id)") }
    deinit { print("-\(id)") }
}

enum Slot { case full(Part), half(Part, Int), empty }

@inline(never) func maybe(_ id: Int) -> Part? { id > 0 ? Part(id) : nil }
@inline(never) func slot(_ id: Int) -> Slot? { .full(Part(id)) }
