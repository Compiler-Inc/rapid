typealias NamedPattern = Regex<(Substring, label: Substring?)>

func buildPattern() -> NamedPattern {
    let pattern = #"^item(?:\s*:\s*(?<label>.+))?$"#
    return try! Regex(pattern).matchingSemantics(.unicodeScalar)
}
