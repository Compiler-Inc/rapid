func rewrite(_ s: String) {
    print(s.replacing(/\s+/, with: " "), s.trimmingPrefix(/\W*/), s.split(separator: /[,;]\s*/))
    print(s.replacing(/(\w)(\d+)/) { m in "\(m.2)\(m.1)" })
    print(s.ranges(of: /\d/).count, s.matches(of: /[a-z]\d/).map { String($0.output) }, s.prefixMatch(of: /\W+\w/)?.output ?? "-")
    var copy = s
    copy.replace(/\d/, with: "#", maxReplacements: 2)
    print(copy, s.starts(with: /\ \ a/), s.firstRange(of: /b\d/) == nil)
}

func options(_ s: String) {
    let word = /abc/
    print(s.contains(word), s.contains(word.ignoresCase()), s.contains(/(?i)abc/), s.contains(/(?i:a)BC/), s.contains(/(?i:a)bc/))
    print("a\nb".contains(/a.b/), "a\nb".contains(/a.b/.dotMatchesNewlines()), "x\ny".matches(of: /^\w/.anchorsMatchLineEndings()).count)
}
