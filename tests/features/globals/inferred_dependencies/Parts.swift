let parts = makeParts("up:down")

private func makeParts(_ text: String) -> [String] {
    text.split(separator: ":").map { String($0) }
}
