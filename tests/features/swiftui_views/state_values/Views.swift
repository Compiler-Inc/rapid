import SwiftUI

struct Counter: View {
    @State private var count = 3
    @State private var name: String
    @State var chosen: Int?
    @State var all: [String] = []

    init(name: String) { _name = State(initialValue: name) }
    var body: some View { Text("\(name) \(count)") }
    var shown: String { "\(name) \(count) \(chosen ?? -1) \(all.count)" }
}
