@MainActor var statusLine = "idle"
@MainActor private(set) var updates = 0

@MainActor
func setStatus(_ text: String) -> String {
    let old = statusLine
    statusLine = text
    updates += 1
    return old
}

struct Banner {
    var width: Int

    @MainActor
    func draw() -> String {
        return "[" + statusLine + "] \(width) \(updates)"
    }
}
