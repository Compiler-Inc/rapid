import SwiftUI

struct Leaf: View {
    let text: String
    var body: some View { Text(text) }
}

final class Holder<Content: View>: NSHostingController<Content> {
    @objc required dynamic init?(coder: NSCoder) {
        nil
    }
}

let c = Holder<Leaf>(coder: NSCoder())
print(c == nil)
