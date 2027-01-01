func rest(of text: String) -> Substring? {
    let prefixed = /x(?<rest>.*)/
    guard let match = text.wholeMatch(of: prefixed) else { return nil }
    let output: (Substring, rest: Substring) = match.output
    return output.rest
}

func width(_ text: String) -> Substring? {
    let pattern = #/(?<number>\d+)(?:px|/)?/#
    guard let match = text.prefixMatch(of: pattern) else { return nil }
    let output = match.output
    return output.number
}

struct Rule {
    let pattern: Regex<Substring>
    let name: String

    static var all: [Rule] {
        return [Rule(pattern: /[a-z]+/, name: "word"), Rule(pattern: /\d+/, name: "number")]
    }
}

func kind(of text: String) -> String {
    for rule in Rule.all {
        if text.wholeMatch(of: rule.pattern) != nil { return rule.name }
    }
    return "other"
}
