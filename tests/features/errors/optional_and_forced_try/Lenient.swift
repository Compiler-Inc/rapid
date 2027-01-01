func parseAll(_ texts: [String]) -> [Int] {
    var out: [Int] = []
    for text in texts {
        if let value = try? parse(text) {
            out.append(value)
        }
    }
    return out
}

func parseOr(_ text: String, _ fallback: Int) -> Int {
    return (try? parse(text)) ?? fallback
}

func flattened(_ text: String) -> String {
    let parsed: Int? = try? parsePositive(text)
    guard let value = parsed else { return "nothing" }
    return "positive \(value)"
}

func known() -> Int {
    return try! parse("4711") + 1
}
