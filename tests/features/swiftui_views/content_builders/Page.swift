import SwiftUI
struct Page: View {
    var title: String?; var n: Int
    var body: some View {
        ViewThatFits(in: .horizontal) {
            row { sign(title) }
            if n > 1 { row { sign(nil); Text("b") } }
            row { EmptyView() }
            row { if n > 2 { Text("x") } else { Color.red } }
        }
        .bar { Text("t").padding(3) }
        .scene(back: { Color.blue }) { Text("f") }
    }
    private func sign(_ t: String?) -> some View { Text(t ?? "-") }
    private func row(@ViewBuilder content: () -> some View) -> some View { HStack(spacing: 2) { content() } }
}
extension View {
    func bar(@ViewBuilder _ bar: () -> some View) -> some View { VStack(spacing: 0) { bar(); self } }
    func scene(@ViewBuilder back: () -> some View, @ViewBuilder front: () -> some View) -> some View { ZStack { back(); self; front() } }
}
@MainActor func kind() -> String { "\(type(of: Page(title: "a", n: 2).body))" }
