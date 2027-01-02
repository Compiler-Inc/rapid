import SwiftUI

struct BoxView<Content: View>: View {
    let content: Content
    var body: some View { content }
}

let v = BoxView(content: Text("ok"))
print(type(of: v.body))
