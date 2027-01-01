import Foundation

@MainActor
final class Button: NSObject {
    var presses = 0

    @objc func press() { presses += 1 }
    @objc var label: String { "pressed \(presses)" }
    @objc func add(_ amount: Int) -> Int {
        presses += amount
        return presses
    }
}

final class Plain: NSObject {
    @objc @MainActor func onMain() -> Int { 5 }
    @objc func anywhere() -> Int { 6 }
}

@MainActor
func pressAll() -> [String] {
    let button = Button()
    button.perform(#selector(Button.press))
    button.perform(#selector(Button.press))
    let label = button.value(forKey: "label") as? String ?? "none"
    let plain = Plain()
    return [label, "\(plain.responds(to: #selector(Plain.onMain)))", "\(plain.onMain() + plain.anywhere())"]
}
