protocol Shelf: Actor {
    var count: Int { get }
    var title: String { get throws }
    func put(_ n: Int) -> Int
}
struct Untitled: Error {}
actor Books: Shelf {
    private(set) var count = 0
    var title: String { "books" }
    func put(_ n: Int) -> Int { preconditionIsolated(); count += n; return count }
}
actor Tools: Shelf {
    var count = 7
    var title: String { get throws { throw Untitled() } }
    func put(_ n: Int) -> Int { preconditionIsolated(); count += 10 * n; return count }
}

func fill(_ shelf: any Shelf) async -> Int { _ = await shelf.put(2); return await shelf.put(1) }
func read(_ shelf: any Shelf) async -> Int { await shelf.count + 1 }
func name(_ shelf: any Shelf) async -> String { (try? await shelf.title) ?? "none" }
func together(_ shelf: isolated any Shelf) -> Int { _ = shelf.put(1); return shelf.put(1) + shelf.count }
func generic<S: Shelf>(_ shelf: isolated S) -> Int { shelf.put(3) * 2 }

func all() async -> [String] {
    var lines: [String] = []
    let shelves: [any Shelf] = [Books(), Tools()]
    for shelf in shelves {
        let filled = await fill(shelf), n = await read(shelf), t = await name(shelf)
        lines.append("\(filled) \(n) \(t) \(await together(shelf)) \(await generic(shelf)) \(await shelves[0].count)")
    }
    return lines
}
func crowd(_ shelf: any Shelf) async -> Int {
    await withTaskGroup(of: Void.self) { group in for _ in 0..<200 { group.addTask { _ = await shelf.put(1) } } }
    return await shelf.count
}
