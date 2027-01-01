import SwiftUI

struct Page: View {
    let id: Int
    var log: (String) -> Void = { _ in }

    var body: some View {
        Color.red
            .frame(width: 30, height: 20)
            .task { log("plain") }
            .task(id: id) { log("with id") }
            .toolbar {
                ToolbarItem { Color.blue }
                ToolbarItem(placement: .automatic) { Color.green }
            }
    }
}
