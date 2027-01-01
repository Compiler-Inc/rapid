func ~= (r: some RegexComponent, s: String) -> Bool { s.wholeMatch(of: r) != nil }
func rxSwitch(_ s: String) -> String {
    switch s { case /ab+/: "ab"; case /\d+/: "digits"; case #/a/b/#: "slash"; default: "other" }
}
