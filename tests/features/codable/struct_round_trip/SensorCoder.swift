import Foundation

func encodedText(_ sensor: Sensor) throws -> String {
    let encoder = JSONEncoder()
    encoder.outputFormatting = [.sortedKeys]
    let data = try encoder.encode(sensor)
    return String(decoding: data, as: UTF8.self)
}

func decodedSensor(_ text: String) throws -> Sensor {
    return try JSONDecoder().decode(Sensor.self, from: Data(text.utf8))
}
