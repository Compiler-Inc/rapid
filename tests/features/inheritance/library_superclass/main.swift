import Foundation

extension TaggedEncoder {
    func twice(_ p: Point) throws -> String { try text(of: p) + text(of: p) }
}

func describe(_ e: TaggedEncoder) -> String { "\(type(of: e)) \(e.title) \(e.calls)" }

func coders() throws {
    let e = TaggedEncoder(tag: "one")
    print(try e.twice(Point(x: 1, y: 2)), e.history(), describe(e))
    let c = CountingEncoder()
    c.tag = "two"
    print(try c.text(of: Point(x: 3, y: 4)), c.last!.x, c.calls, describe(c), c is JSONEncoder)
    let any: JSONEncoder = c
    print((any as? CountingEncoder)?.last?.y ?? -1, any is PlainEncoder)
}
try coders()
var gone: TaggedEncoder? = CountingEncoder()
print(gone!.title)
gone = nil
print("after")
print(try PlainDecoder().decode([Int].self, from: "[1, 2]".data(using: .utf8)!))

let r = PointReader(limit: 1)
print(try r.read("{\"x\": 5, \"y\": 6}").y, try r.read("{\"x\": 7, \"y\": 8}").x, r.seen.count, r.sum, r.limit)
let names = Remembering<[String]>(limit: 2)
print(try names.read("[\"a\", \"b\"]"), names.seen, type(of: names), names === r)
