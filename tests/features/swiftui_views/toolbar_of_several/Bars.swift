import SwiftUI

/* Two items in one `if` are one value of a type with a parameter pack, behind an Optional. */
struct Bars: View {
    let editing: Bool
    var body: some View {
        Text("page").toolbar {
            if editing {
                ToolbarItem(placement: .cancellationAction) { Button("Close") {} }
                ToolbarItem(placement: .principal) { Color.clear.frame(width: 1, height: 1) }
            }
        }
    }
}

struct Three: View {
    var body: some View {
        Text("page").toolbar {
            ToolbarItem { Text("a") }
            ToolbarItem { Text("b") }
            ToolbarItemGroup { Text("c"); Text("d") }
        }
    }
}
