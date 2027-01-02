import SwiftUI

private struct Holder: View {
    @State private var item: Int?
    var body: some View { Text("\(item ?? topLevelValue)") }
}

let _ = Holder()
print("ok")
