/// Types with the names of interface types, in a module that imports none.
struct Text {
    let length: Int
    init(_ words: String...) { length = words.reduce(0) { $0 + $1.utf8.count } }
    func padding(_ amount: Int) -> Int { length + 2 * amount }
}

struct Button {
    let title: String
    let action: (Int) -> Int
    init(_ title: String, action: @escaping (Int) -> Int) {
        self.title = title
        self.action = action
    }
}

struct VStack {
    let parts: [Int]
    init(spacing: Int, _ build: () -> [Int]) { parts = build().map { $0 + spacing } }
}

func page() -> [String] {
    let text = Text("ab", "cde")
    let button = Button("press") { $0 * 10 }
    let stack = VStack(spacing: 100) { [text.length, text.padding(4), button.action(7)] }
    return ["\(text.length)", button.title, "\(stack.parts)"]
}
