struct Box {
    let text: String
    init(text: String) { self.text = text }
    init(count: Int) { self.text = String(count) }
}

func show() -> String {
    let a = Box(text: Badge.ready.render(prefix: true))
    let b = Box(text: Badge.done.render(suffix: "!"))
    return a.text + " " + b.text
}

print(show())
