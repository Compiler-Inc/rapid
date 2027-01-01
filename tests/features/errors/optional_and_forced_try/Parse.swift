enum ParseProblem: Error {
    case empty
    case notANumber(String)
}

func parse(_ text: String) throws -> Int {
    guard !text.isEmpty else { throw ParseProblem.empty }
    guard let value = Int(text) else { throw ParseProblem.notANumber(text) }
    return value
}

func parsePositive(_ text: String) throws -> Int? {
    let value = try parse(text)
    return value > 0 ? value : nil
}
