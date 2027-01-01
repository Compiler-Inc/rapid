import Foundation
extension Notification.Name { static let tick = Notification.Name("tick") }
@MainActor final class Counter {
    var total = 0
    func run(_ s: AsyncStream<Int>) async -> [Int] {
        let k = 3
        var out: [Int] = []
        for await x in s.map({ $0 + k }).filter({ $0 > 4 }) { out.append(x); total += x }
        return out
    }
    func ticks(_ n: Int) async -> Int {
        let names = NotificationCenter.default.notifications(named: .tick).map { _ in () }
        let sender = Task { for _ in 0..<n { NotificationCenter.default.post(name: .tick, object: nil); await Task.yield() } }
        var seen = 0
        for await _ in names { seen += 1; if seen == n { break } }
        await sender.value
        return seen
    }
}
