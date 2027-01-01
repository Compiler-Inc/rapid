func run() {
    let text = "hello world"
    let tail = text.dropFirst(6)
    print(tail.utf8Span.count)
}
