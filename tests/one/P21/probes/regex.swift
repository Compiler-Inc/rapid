import _StringProcessing
func r_plain() -> Regex<Substring> { /ab+c/ }
func r_groups() -> Regex<(Substring, year: Substring, Substring?)> { /(?<year>\d+)(x)?/ }
