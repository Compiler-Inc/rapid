func drain(_ n: Int, _ e: FeedError?) async -> String {
    var sum = 0
    do {
        for try await v in feed(n, failing: e) { sum += v }
        return "sum \(sum)"
    } catch FeedError.closed(let code) {
        return "closed \(code) after \(sum)"
    } catch {
        return "other \(error) after \(sum)"
    }
}
func passOn(_ n: Int) async throws -> Int {
    var last = 0
    for try await v in feed(n, failing: .lost) { last = v }
    return last
}
