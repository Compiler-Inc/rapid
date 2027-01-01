import SwiftUI

struct Panel: View {
    @State var count = 0
    @Binding var isOn: Bool
    var title: String

    var body: some View { Text(title) }
    var shown: String { "\(count) \(isOn) \(title)" }
}

struct Plain: View {
    @State var names = ["a", "b"]
    @State var note: String?
    var size = 3

    var body: some View { Text("\(size)") }
    var shown: String { "\(names) \(note ?? "none") \(size)" }
}

struct Hidden: View {
    @State private var chosen: Int?
    @State private var total = 4
    @State private var seen: Set = [1, 2]
    var title: String

    var body: some View { Text(title) }
    var shown: String { "\(chosen.map(String.init) ?? "none") \(total) \(seen.count) \(title)" }
}

struct Started: View {
    @State private var count: Int
    @State private var text = "unset"
    @State private var other: Double = 1
    @State var open: Bool

    init(count: Int, text: String) {
        self.count = count
        self.open = count > 2
        _text = State(initialValue: text)
        _other = State(wrappedValue: Double(count) / 2)
    }

    var body: some View { Text(text) }
    var shown: String { "\(count) \(text) \(other) \(open)" }
}

struct Holder<Value: CustomStringConvertible>: View {
    @State var value: Value
    @State private var copies: [Value] = []
    let mark: String

    var body: some View { Text(value.description) }
    var shown: String { "\(value.description) \(copies.count) \(mark)" }
}

struct Linked: View {
    @State private var number = 12
    @State private var pair = (left: 1, right: "r")

    var body: some View { Text("\(number)") }
    var link: Binding<Int> { $number }
    var part: Binding<String> { $pair.right }
}
