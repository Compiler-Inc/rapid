import SwiftUI

struct Panel: View {
    @Binding var request: Int?
    let title: String
    @State private var isShown = false
    @State private var counter = Counter()
    @State private var names = ["one": 1]

    var body: some View {
        Text(isShown ? title : "\(title) \(counter.count) \(names.count)")
    }

    func use() -> [Int] {
        request = counter.step()
        return [counter.step(), names["one"] ?? 0]
    }
}

@MainActor
func panel(_ request: Binding<Int?>) -> Panel { Panel(request: request, title: "panel") }
