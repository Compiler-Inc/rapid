enum Label {
    case text(String)
}
extension Label: ExpressibleByStringLiteral {
    init(stringLiteral value: String) { self = .text(value) }
}
extension Label: ExpressibleByStringInterpolation {
    init(stringInterpolation value: Label.StringInterpolation) {
        self = .text("rendered \(value)")
    }
}
let label: Label = "amount \(42)"
if case .text(let line) = label { print(line) }

protocol Entry {
    associatedtype Part = String
    init(part: Part)
}
struct Row: Entry {
    let text: String
    init(part value: Row.Part) { text = String(describing: value) }
}
enum Other {
    enum Row { typealias Part = Int }
}
struct Count: Entry {
    let amount: Int
    init(part value: Other.Row.Part) { amount = value }
}
print(Row(part: "item").text, Count(part: 9).amount)
