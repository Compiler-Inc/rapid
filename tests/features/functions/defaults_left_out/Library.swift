func words(_ text: String) -> [String] { text.split(separator: " ").map { String($0) } }

func fields(_ text: String) -> [String] {
    text.split(separator: ",", omittingEmptySubsequences: false).map { String($0) }
}

func firstWord(_ text: String) -> String { String(text.split(separator: " ", maxSplits: 1)[0]) }

func runs<C: Collection>(_ values: C, without gap: C.Element) -> Int where C.Element: Equatable {
    values.split(separator: gap).count
}

func digits(_ text: String) -> [Substring] { text.split(whereSeparator: { !$0.isNumber }) }
