struct Label {
    static let current = Label(text: "field")
    let text: String
}
func render(_ suffix: String) -> String {
    "label: \(Label.current.text)\(suffix)"
}
print(render("!"), render(String(repeating: "a", count: 300)).count)
