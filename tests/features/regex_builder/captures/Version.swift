import RegexBuilder
func b1() {
    let r = Regex { "v"; Capture { OneOrMore(.digit) }; "."; Capture { OneOrMore(.digit) } }
    if let m = "v12.34".wholeMatch(of: r) { print(m.1, m.2, type(of: r)) }
}
