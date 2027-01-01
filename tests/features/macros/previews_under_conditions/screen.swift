#if canImport(SwiftUI)
import SwiftUI

struct Screen: View {
    @State private var on = false
    var name: String

    var body: some View {
        Toggle(name, isOn: $on)
    }

    static func label(_ n: Int) -> String { "screen \(n)" }
}

#if DEBUG
#Preview("Debug only") { Screen(name: "debug") }
#endif

#Preview {
    struct Holder: View {
        @State var value = 1
        var body: some View { Stepper("n", value: $value) }
    }
    return Holder()
}
#endif

@MainActor func labels() -> [String] { (1...3).map { Screen.label($0) } }
