// Values of enums whose library may give them more cases. Compiled by the stock compiler.
import Foundation

struct Key: CodingKey {
    var stringValue: String
    var intValue: Int? { nil }
    init(stringValue: String) { self.stringValue = stringValue }
    init?(intValue: Int) { nil }
}
@inline(never) func context(_ text: String) -> DecodingError.Context { .init(codingPath: [Key(stringValue: "a")], debugDescription: text) }
@inline(never) func text(_ rule: FloatingPointRoundingRule) -> String { "\(rule)" }
@inline(never) func text(_ part: Calendar.Component) -> String { "\(part)" }
@inline(never) func text(_ error: DecodingError) -> String {
    switch error {
    case .typeMismatch(let type, let c): return "type \(type) \(c.debugDescription)"
    case .valueNotFound(let type, let c): return "value \(type) \(c.debugDescription)"
    case .keyNotFound(let key, let c): return "key \(key.stringValue) \(c.debugDescription) \(c.codingPath.count)"
    case .dataCorrupted(let c): return "data \(c.debugDescription)"
    @unknown default: return "other"
    }
}
@inline(never) func encoded(_ how: JSONEncoder.DateEncodingStrategy) -> String {
    let encoder = JSONEncoder()
    encoder.dateEncodingStrategy = how
    return (try? encoder.encode([Date(timeIntervalSince1970: 0)])).map { String(decoding: $0, as: UTF8.self) } ?? "nothing"
}
let rules: [FloatingPointRoundingRule] = [.toNearestOrAwayFromZero, .toNearestOrEven, .up, .down, .towardZero, .awayFromZero]
let parts: [Calendar.Component] = [.era, .year, .month, .day, .hour, .nanosecond, .timeZone]
let errors: [DecodingError] = [.typeMismatch(Int.self, context("t")), .valueNotFound(String.self, context("v")),
                               .keyNotFound(Key(stringValue: "k"), context("n")), .dataCorrupted(context("d"))]
let pauses: [DispatchTimeInterval] = [.seconds(3), .milliseconds(4), .microseconds(5), .nanoseconds(6), .never]
