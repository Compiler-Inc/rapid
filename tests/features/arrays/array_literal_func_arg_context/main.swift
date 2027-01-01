enum Kind { case alpha, beta, gamma }
func pair(_ kind: Kind, _ values: [Int], _ notes: [String]) -> (Int, String)? {
    guard !values.isEmpty else { return nil }
    return (values[0], notes.first ?? "\(kind)")
}
func collect(_ a: [Int], _ b: [Int], _ c: [Int], _ notes: [String]) -> [(Int, String)] {
    return [
        (.alpha, a, []),
        (.beta, b, notes),
        (.gamma, c, []),
    ].compactMap(pair)
}
print(collect([1], [2], [], ["ok"]).count)
