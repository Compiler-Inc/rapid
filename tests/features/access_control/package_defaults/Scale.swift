package enum Scale {
    package static func text(_ value: Double, unit: String = "km", digits: Int = 1 + 1) -> String {
        "\(value) \(unit) \(digits)"
    }
}

package struct Label {
    package var text: String
    package init(_ text: String = "none", times: Int = 2) { self.text = String(repeating: text, count: times) }
    package subscript(_ i: Int = 1, plus: Int = 3) -> Int { i + plus }
}

package class Desk {
    package init(name: String = "desk") { self.name = name }
    package func sign(_ mark: String = "*") -> String { name + mark }
    let name: String
}
