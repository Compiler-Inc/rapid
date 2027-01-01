import Foundation

func pathText(_ path: [any CodingKey]) -> String {
    return path.map { key in
        if let index = key.intValue { return "#\(index)" }
        return key.stringValue
    }.joined(separator: ".")
}

func parse(_ text: String) -> String {
    do {
        let reading = try JSONDecoder().decode(Reading.self, from: Data(text.utf8))
        return "ok \(reading.station) \(reading.value) \(reading.tags.count) \(reading.detail.depth)"
    } catch DecodingError.keyNotFound(let key, let context) {
        return "missing \(key.stringValue) at [\(pathText(context.codingPath))]"
    } catch DecodingError.typeMismatch(let type, let context) {
        return "mismatch \(type) at [\(pathText(context.codingPath))]"
    } catch DecodingError.valueNotFound(let type, let context) {
        return "null \(type) at [\(pathText(context.codingPath))]"
    } catch let error as DecodingError {
        if case .dataCorrupted = error { return "corrupted" }
        return "other decoding error"
    } catch {
        return "unexpected error"
    }
}
