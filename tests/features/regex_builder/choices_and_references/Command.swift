import RegexBuilder
func b2() {
    let num = Reference(Int.self)
    let r = Regex {
        Anchor.startOfSubject
        ChoiceOf { "add"; "sub" }
        ZeroOrMore(.whitespace)
        TryCapture(as: num) { OneOrMore(.digit) } transform: { Int($0) }
        Optionally { ","; Capture(OneOrMore(.word)) }
        Repeat(1...3) { "!" }
        Lookahead { "?" }
    }
    if let m = "add 42,ab!!?".firstMatch(of: r) { print(m[num] + 1, m.1, m.2 as Any) }
}
