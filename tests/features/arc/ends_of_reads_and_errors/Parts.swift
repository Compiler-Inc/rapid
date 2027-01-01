struct Broken: Error {}

final class Part {
    let id: Int
    init(_ id: Int) { self.id = id; print("+\(id)") }
    deinit { print("-\(id)") }
    subscript(index: Int) -> Int { print("read \(id)"); return id + index }
    func check(_ value: Int) throws -> Int { throw Broken() }
}

protocol Numbered { var number: Int { get } }

struct Label: Numbered {
    let part: Part
    var number: Int { part.id }
}

struct Shelf<Item> {
    let item: Item
    let part: Part
    subscript(index: Int) -> Int { print("shelf"); return part.id + index }
}

@inline(never) func part(_ id: Int) -> Part { Part(id) }
@inline(never) func label(_ id: Int) -> any Numbered { Label(part: Part(id)) }
@inline(never) func shelf<Item>(_ item: Item, _ id: Int) -> Shelf<Item> { Shelf(item: item, part: Part(id)) }
@inline(never) func show(_ a: Int, _ b: Int) { print("show", a, b) }
@inline(never) func fail(_ value: Int) throws -> Int { print("fail"); throw Broken() }
@inline(never) func three(_ a: Part, _ b: Int, _ c: Int) { print("three") }
