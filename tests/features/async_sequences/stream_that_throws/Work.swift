struct Cut: Error { let at: Int }
func numbers(_ end: Int) -> AsyncThrowingStream<Int, any Error> {
    AsyncThrowingStream { c in
        Task { for i in 0..<end { c.yield(i); await Task.yield() }; c.finish(throwing: end % 2 == 0 ? nil : Cut(at: end)) }
    }
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    for r in 0..<rounds {
        var sum = 0
        do { for try await i in numbers(r % 10) { sum += i }; if r % 2 == 1 { bad += 1 } }
        catch let c as Cut { if c.at != r % 10 { bad += 1 } } catch { bad += 1 }
        let e = r % 10
        if sum != e * (e - 1) / 2 { bad += 1 }
    }
    return "bad \(bad)"
}
