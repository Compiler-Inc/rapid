import AppKit
final class V: NSTextView, NSTextFieldDelegate { override func windowLevel() -> Int { 3 }; func controlTextDidChange(_ n: Notification) { print("changed") } }
let v = V(frame: CGRect(x: 0, y: 0, width: 9, height: 9)), n = Notification(name: .init("x"))
MainActor.assumeIsolated { print(both(v), both2(v), many([v]), gen(v), ask(v, n), ask2(v, n)) }
