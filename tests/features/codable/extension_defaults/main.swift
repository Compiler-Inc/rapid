import Foundation

protocol Constant: Codable {
    init()
}
extension Constant {
    init(from decoder: Decoder) throws { self.init() }
    func encode(to encoder: Encoder) throws {
        var box = encoder.singleValueContainer()
        try box.encode(9)
    }
}

struct Entry: Codable {
    let read: () -> Int
    init() { read = { 4 } }
}
extension Entry: Constant {}

let bytes = try JSONEncoder().encode(Entry())
print(String(decoding: bytes, as: UTF8.self))
print(try JSONDecoder().decode(Entry.self, from: bytes).read())
