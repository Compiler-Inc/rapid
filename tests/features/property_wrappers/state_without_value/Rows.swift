import SwiftUI

typealias Mark = Int?

struct Row: View {
    @State var note: String?
    var size = 3
    var body: some View { Text("\(size)") }
    var shown: String { "\(note ?? "none") \(size)" }
}

struct Written: View {
    @State var note: String? = nil
    @State var other = Optional<Int>.some(4)
    @State var twice: Int??
    @State var forced: String!
    var body: some View { Text("w") }
    var shown: String { "\(note ?? "none") \(other ?? 0) \(twice == nil) \(forced ?? "nothing")" }
}

struct Mixed<Value>: View {
    @State var value: Value?
    @State var mark: Mark
    private(set) var count = 1
    var body: some View { Text("m") }
    var shown: String { "\(value.map { "\($0)" } ?? "no value") \(mark ?? -1) \(count)" }
}

struct Own: View {
    @State var note: String?
    var size: Int
    init(size: Int) { self.size = size }
    init(note: String) { self.note = note; size = 1 }
    var body: some View { Text("o") }
    var shown: String { "\(note ?? "none") \(size)" }
}

@MainActor func rowsOfThisFile() -> [String] { [Row().shown, Row(note: "here").shown, Written().shown, Mixed<Int>(mark: 2).shown] }
