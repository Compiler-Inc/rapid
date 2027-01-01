@MainActor
public final class Counter {
    private(set) var count = 0
    init() {}
    func step() -> Int {
        count += 1
        return count
    }
}
