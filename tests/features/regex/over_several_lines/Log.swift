/* A pattern over several lines has comments, and white space in it means nothing. */
func report(_ s: String) {
    let line = #/
        (?<level> [A-Z]+ ) \s*   # the level (a word)
        \[ (?<module> [^\]]+ ) \] \ (?# one space)
        (?<text> .* )
      /#
    guard let m = s.wholeMatch(of: line) else { return print("no log line:", s) }
    print(m.level, m.module, m.text, separator: "|")
}

func paths(_ s: String) {
    print(s.matches(of: #/a/(b|c)/#).map(\.1), s.contains(##/x/#y/##))
}
