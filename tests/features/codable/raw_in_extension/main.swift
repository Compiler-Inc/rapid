import Foundation

func roundTrip<T: Codable>(_ value: T) throws -> T {
    let data = try JSONEncoder().encode(value)
    print(String(decoding: data, as: UTF8.self))
    return try JSONDecoder().decode(T.self, from: data)
}

print(try roundTrip(Label("blue")).text)
print(try roundTrip(Position(offset: 8)).offset)
let invalid = try? JSONDecoder().decode(Label.self, from: Data("\"\"".utf8))
print(invalid == nil)
