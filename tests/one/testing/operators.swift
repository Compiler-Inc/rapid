// What stands on the right of an operator in a check takes its type from the operator: `nil`, `.one`, a literal.
import Testing

enum Kind: Equatable { case one, two(Int) }

struct Part: Equatable, Comparable {
    var n = 0
    var kind = Kind.one
    var size: Int?
    var list: [Int] = []
    var flag: Bool?
    static let zero = Part()
    static func < (a: Part, b: Part) -> Bool { a.n < b.n }
}

func given() throws -> Int? { 1 }

@Test func operators() throws {
    let part = Part(), text: String? = "a", x = 1.5, table: [String: Int] = [:]
    #expect(text == nil)
    #expect(part.size == nil)
    #expect(part.size != nil)
    #expect(part.kind == .two(2))
    #expect(part.kind != .one, "note \(part.n)")
    #expect(part != .zero)
    #expect(part < .zero)
    #expect(part.list == [1, 2])
    #expect(table == ["a": 1])
    #expect(table["x"] == 1)
    #expect(x == 1)
    #expect(part.size == 3)
    #expect(try given() == 2)
    #expect(try given() == nil)
    #expect(text == "b")
    #expect(part.flag == true)
    #expect(part.list.count == 1 && part.n == 0)
    #expect(1...3 ~= part.n)
    #expect(part.list.map { $0 + 1 } == [2])
    #expect(text?.count == 2)
    #expect(nil == text)
    #expect(.two(1) == part.kind)
}
