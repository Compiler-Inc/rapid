import SwiftUI
func styled<S: LabelStyle>(_ style: S) -> S { style }
struct Row<S, C> where S: ToggleStyle {}
extension Row where C == Int { init(_ style: S) {} }
let first = styled(.iconOnly)
let row = Row(.switch)
func calls() { _ = styled(.titleOnly) }
struct Clock: View {
    var body: some View {
        TimelineView(.animation) { _ in Text("a") }
        TimelineView(.periodic(from: .now, by: 1)) { _ in Text("b") }
        TimelineView(.animation(minimumInterval: 1, paused: false)) { _ in Text("c") }
    }
}
