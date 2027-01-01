import Foundation

enum Value: Equatable, Sendable { case text(String), flag(Bool), number(Double) }

enum Values {
    static func encode(_ metadata: [String: Any]) -> [String: Value] {
        var values: [String: Value] = [:]
        for (key, raw) in metadata {
            if let text = raw as? String {
                values[key] = .text(text)
            } else if let date = raw as? Date {
                values[key] = .text(Date.ISO8601FormatStyle(includingFractionalSeconds: true).format(date))
            } else if let number = raw as? NSNumber {
                if CFGetTypeID(number) == CFBooleanGetTypeID() {
                    values[key] = .flag(number.boolValue)
                } else if number.doubleValue.isFinite {
                    values[key] = .number(number.doubleValue)
                }
            } else {
                values[key] = .text(String(describing: raw))
            }
        }
        return values
    }

    static func grouped(_ pairs: [(day: Int, name: String)]) -> [Int: [String]] {
        var groups: [Int: [String]] = [:]
        for (day, name) in pairs where !name.isEmpty {
            groups[day, default: []].append(name)
        }
        return groups
    }

    static func frequency(_ value: Double?) -> Double? {
        value.flatMap { $0 > 0 ? $0 : nil }
    }

    static func latest(_ dates: [Date]) -> Date {
        let latest = dates.map(\.timeIntervalSince1970).max()
        return max(Date(timeIntervalSince1970: 10), latest.map { Date(timeIntervalSince1970: $0) } ?? .distantPast)
    }

    static func guarded<T>(_ read: () async throws -> T) async throws -> T {
        do {
            return try await read()
        } catch let error as CocoaError where error.code == .fileNoSuchFile {
            throw CancellationError()
        }
    }
}
