func length(_ text: String) -> Int { text.utf8Span.count }

func run() {
    print(length("héx"), length("a long string that does not fit into the small form at all"))
}
