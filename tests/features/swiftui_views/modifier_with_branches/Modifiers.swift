import SwiftUI

// The builder of `body` is written in the protocol only, whose requirement names its parameter by an alias of Self.
struct Swap: ViewModifier {
    let on: Bool
    func body(content: Content) -> some View {
        if on { Color.red } else { content }
    }
}

struct Written: ViewModifier {
    let step: Int
    func body(content: _ViewModifier_Content<Written>) -> some View {
        switch step {
        case 0: content
        case 1: Color.green
        default: EmptyView()
        }
    }
}

// A return turns the builder off.
struct Returned: ViewModifier {
    func body(content: Content) -> some View {
        return content
    }
}

struct Tile: View {
    var body: some View { Color.black }
}
