import SwiftUI
func styled<S: LabelStyle>(_ style: S) -> S { style }
struct Row<S, C> where S: ToggleStyle {}
extension Row where C == Int { init(_ style: S) {} }
let first = styled(.switch)
let row = Row(.iconOnly)
func calls() { _ = styled(.nothing) }
let clock = TimelineView(.bordered) { _ in Text("a") }
let other = TimelineView(IconOnlyLabelStyle()) { _ in Text("a") }
