@available(macOS 15, iOS 18, *)
func run(_ limit: Int) async -> String {
    var sum = 0
    do {
        for try await v in Checked(limit: limit) { sum += v }
    } catch {
        switch error {
        case .at(let n): return "at \(n) sum \(sum)"
        }
    }
    return "none"
}
@available(macOS 15, iOS 18, *)
func pass(_ limit: Int) async throws(Trouble) -> Int {
    var sum = 0
    for try await v in Checked(limit: limit) { if v > 5 { return sum }; sum += v }
    return sum
}
