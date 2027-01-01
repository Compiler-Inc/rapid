struct Missing: Error { var place: Int }

protocol Source {
    subscript(_ i: Int) -> Int { get async throws }
    subscript(now i: Int) -> Int { get throws }
    subscript(name i: Int) -> String { get }
    var name: String { get async throws }
}

struct Shelf: Source {
    var items: [Int]
    subscript(_ i: Int) -> Int {
        get async throws {
            await Task.yield()
            if i >= items.count { throw Missing(place: i) }
            return items[i]
        }
    }
    subscript(now i: Int) -> Int {
        get throws {
            if i >= items.count { throw Missing(place: -i) }
            return items[i]
        }
    }
    subscript(name i: Int) -> String { "item \(i)" }
    var name: String {
        get async throws {
            if items.isEmpty { throw Missing(place: 99) }
            return "shelf"
        }
    }
}

final class Room {
    let source: any Source
    init(_ source: any Source) { self.source = source }
    var next: Room? { self }
    subscript(_ word: String) -> String {
        get async { await Task.yield(); return word + "!" }
    }
}
