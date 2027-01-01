import SwiftUI

struct Page: View {
    enum Part { static let first = 1 }
    static var usual: Int { 4 }
    private static let names = ["a", "b"]

    let id: Int
    @State private var part = Part.first
    @State private var number: Int = usual
    @State private var name: String? = names.first
    @State var open = names
    @Environment(\.locale) private var locale

    init(id: Int) { self.id = id }
    var body: some View { Text("\(id) \(number)") }
    func show() { print(id, part, number, name ?? "none", open) }
}

struct Small: View {
    static let five = 5
    var number = five
    @State var state = five
    var body: some View { Text("\(state)") }
    func show() { print(number, state) }
}
