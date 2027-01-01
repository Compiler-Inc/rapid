extension AsyncSequence {
    func collect() async rethrows -> [Element] {
        var out: [Element] = []
        for try await e in self { out.append(e) }
        return out
    }
    func forEach(_ body: (Element) async throws -> Void) async rethrows {
        for try await e in self { try await body(e) }
    }
}
extension AsyncSequence where Element: Equatable {
    func count(of wanted: Element) async rethrows -> Int {
        var n = 0
        for try await e in self where e == wanted { n += 1 }
        return n
    }
}
