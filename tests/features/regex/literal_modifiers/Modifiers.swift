func extendedIgnoresCase(_ s: String) -> Bool {
    let pattern = #/
        ^ (?:
            alpha | beta | gamma
            | [0-9a-f]{8}
            | \d{6,}
        ) $
    /#.ignoresCase()
    return s.wholeMatch(of: pattern) != nil
}

func scalarSemantics(_ s: String) -> (String, String?)? {
    let pattern = /^(head|tail)(?:: "([\s\S]*?)")?(?:\r?\n|$)/.matchingSemantics(.unicodeScalar)
    guard let m = s.prefixMatch(of: pattern) else { return nil }
    return (String(m.output.1), m.output.2.map(String.init))
}

func dotMatchesNewlines(_ s: String) -> Bool {
    s.contains(/first.second/.dotMatchesNewlines())
}
