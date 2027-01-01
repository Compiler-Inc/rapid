import Foundation

struct Point: Codable { var x: Int; var y: Int }

/// Behind a class of a library that may change: nobody but the runtime knows where the properties are.
class TaggedEncoder: JSONEncoder, @unchecked Sendable {
    var tag = "plain"
    var calls: Int8 = 0
    private var log: [String] = []

    override init() {
        super.init()
        outputFormatting = [.sortedKeys]
    }

    init(tag: String) {
        self.tag = tag
        super.init()
        outputFormatting = [.sortedKeys]
    }

    deinit { if tag == "plain" { print("no more \(calls)") } }

    func text<T: Encodable>(of value: T) throws -> String {
        calls += 1
        log.append("\(tag) \(calls)")
        return String(data: try encode(value), encoding: .utf8)!
    }

    func history() -> [String] { log }
    var title: String { "encoder " + tag }
}

class CountingEncoder: TaggedEncoder, @unchecked Sendable {
    var last: Point?
    override var title: String { "counting " + super.title }
    override func text<T: Encodable>(of value: T) throws -> String {
        last = value as? Point
        return "#" + (try super.text(of: value))
    }
}

class PlainEncoder: JSONEncoder, @unchecked Sendable {}
class PlainDecoder: JSONDecoder, @unchecked Sendable {}

class Remembering<Value: Decodable>: JSONDecoder, @unchecked Sendable {
    var seen: [Value] = []
    let limit: Int

    init(limit: Int) {
        self.limit = limit
        super.init()
    }

    func read(_ text: String) throws -> Value {
        let value = try decode(Value.self, from: text.data(using: .utf8)!)
        if seen.count < limit { seen.append(value) }
        return value
    }
}

final class PointReader: Remembering<Point>, @unchecked Sendable {
    var sum = 0
    override func read(_ text: String) throws -> Point {
        let p = try super.read(text)
        sum += p.x + p.y
        return p
    }
}
