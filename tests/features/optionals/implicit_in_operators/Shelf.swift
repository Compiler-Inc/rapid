/// A value of type T! is a T? wherever an operator takes one, and is unwrapped only where none does.
final class Shelf {
    var name: String!
    var count: Int!
    var size: Double!
    var isOpen: Bool! = true
    init(_ name: String?, _ count: Int?) { self.name = name; self.count = count; size = count.map(Double.init) }
}

func isNamed(_ shelf: Shelf, _ name: String) -> Bool { shelf.name == name }
func isOther(_ shelf: Shelf, _ name: String) -> Bool { shelf.name != name }
func isMaybe(_ shelf: Shelf, _ name: String?) -> Bool { name == shelf.name }
func isLiteral(_ shelf: Shelf) -> Bool { shelf.count == 3 && shelf.name != "b" }
func agree(_ a: Shelf, _ b: Shelf) -> Bool { a.count == b.count }
func isEmpty(_ shelf: Shelf) -> Bool { shelf.name == nil || nil == shelf.count }
func isSmall(_ shelf: Shelf) -> Bool { shelf.count < 4 }
func next(_ shelf: Shelf) -> Int { shelf.count + 1 }
func double(_ shelf: Shelf) -> Double { 2 * shelf.size + shelf.size / 4 }
func longer(_ shelf: Shelf) -> String { shelf.name + "!" }
func shut(_ shelf: Shelf) -> Bool { !shelf.isOpen }
func both(_ shelf: Shelf) -> Bool { shelf.isOpen && shelf.count >= 3 }
func named(_ shelf: Shelf) -> String { shelf.name ?? "nobody" }
func ordered(_ shelves: [Shelf]) -> [Int] { shelves.sorted { $0.count < $1.count }.map { $0.count } }
func grown(_ shelf: Shelf) -> Int { shelf.count += 2; return shelf.count }
func same(_ shelf: Shelf, _ name: String) -> Bool { guard shelf.name != name else { return true }; return false }
func found(_ table: [AnyHashable: Any], _ key: String) -> Int? { table[key] as? Int }
