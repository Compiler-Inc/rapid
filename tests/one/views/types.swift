import SwiftUI

/* A view is never shown. Its type tells how it was put together, and dump what was stored in it. Addresses differ from
 * run to run. */
@MainActor func show<V: View>(_ name: String, _ view: V) {
    print("==", name, String(reflecting: type(of: view)))
    var text = ""
    dump(view, to: &text, maxDepth: 12)
    print(text.replacing(#/0x[0-9a-f]+/#, with: "address"), terminator: "")
}

@MainActor func showBody<V: View>(_ name: String, _ view: V) {
    show(name, view.body)
}

struct Row: View {
    let title: String
    var count = 1
    var body: Text { Text(verbatim: "\(title) \(count)") }
}

struct Pair<A: View, B: View>: View {
    let first: A
    let second: B
    init(@ViewBuilder first: () -> A, @ViewBuilder second: () -> B) {
        self.first = first()
        self.second = second()
    }
    var body: Never { fatalError() }
}

/* Takes a view only through its conformance. */
@MainActor func erase<V: View>(_ view: V) -> AnyView { AnyView(view) }

/* ---- Overloads of which one is newer than the oldest system that the program is for ---- */

@available(macOS 26.1, *) func newer(_ x: Int) -> String { "new" }
func newer<T>(_ x: T) -> String { "old" }
@available(*, unavailable) func gone(_ x: Int) -> String { "gone" }
func gone<T>(_ x: T) -> String { "there" }
struct Meter {
    func read(_ x: Int?) -> String { "old" }
    static func + (a: Meter, b: Int?) -> String { "old" }
}
extension Meter {
    @available(macOS 26.1, *) func read(_ x: Int) -> String { "new" }
    @available(macOS, introduced: 26.1, message: "*, unavailable") static func + (a: Meter, b: Int) -> String { "new" }
}
@available(macOS 26.1, *) extension Meter { func again(_ x: Int) -> String { "new" } }
extension Meter { func again(_ x: Int?) -> String { "old" } }
