import Foundation

func read<T: Decodable>(_ type: T.Type, _ text: String) throws -> T {
    let made: T = try JSONDecoder().decode(type, from: Data(text.utf8))
    return made
}

func parts() throws -> [Part] {
    let lamp = Lamp()
    lamp.watts = 60
    let lit = try read(Lamp.self, "{\"watts\": 7}")
    print(lit.watts, String(decoding: try JSONEncoder().encode(lamp), as: UTF8.self))
    let wheel = try read(Wheel.self, "{\"size\": 4}"), tyre = try read(Tyre.self, "{\"size\": 5, \"name\": \"n\"}")
    return [wheel, tyre, lit, Part(from: "shop")]
}
