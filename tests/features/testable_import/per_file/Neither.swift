import Other

private struct Box {
    func get(_ x: Any) -> String { "own Box" }
}

func neither() {
    print(Box().get(3), Item().text(), nobody, separator: ", ")
}
