import Foundation

func text<T: Encodable>(_ value: T) throws -> String {
    let encoder = JSONEncoder()
    encoder.outputFormatting = .sortedKeys
    return String(decoding: try encoder.encode(value), as: UTF8.self)
}

func read<T: Decodable>(_ type: T.Type, _ text: String) -> T? {
    do {
        return try JSONDecoder().decode(type, from: Data(text.utf8))
    } catch DecodingError.keyNotFound(let key, _) {
        print("no key", key.stringValue)
    } catch {
        print("other error")
    }
    return nil
}
