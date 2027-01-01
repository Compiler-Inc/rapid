func hasDigits(_ text: String) -> Bool { return text.contains(/[0-9]+/) }

func joined(_ text: String) -> String { return text.replacing(/\s+/, with: "_") }

func setting(_ line: String) -> (Substring, Substring)? {
    guard let match = line.firstMatch(of: /(\w+)=(\w+)/) else { return nil }
    let output = match.output
    return (output.1, output.2)
}

func pairs(_ text: String) -> [Substring] {
    return text.matches(of: /a./).map { $0.output }
}

func items(_ line: String) -> [Substring] { return line.split(separator: /,\s*/) }
