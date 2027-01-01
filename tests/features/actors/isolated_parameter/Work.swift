actor Log {
    var lines: [Int] = []
    nonisolated let name = "log"
}
func append(_ n: Int, to log: isolated Log) { log.lines.append(n); log.lines.append(-n) }
func both(_ log: isolated Log, _ body: @Sendable (isolated Log) -> Void) { body(log); body(log) }
extension Actor { func perform<R: Sendable>(_ body: @Sendable (isolated Self) throws -> R) rethrows -> R { try body(self) } }
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        let log = Log()
        await withTaskGroup(of: Void.self) { g in
            for i in 1...40 { g.addTask { await append(i, to: log) } }
        }
        let torn = await log.perform { l in
            stride(from: 0, to: l.lines.count, by: 2).filter { l.lines[$0] != -l.lines[$0 + 1] }.count
        }
        await both(log) { $0.lines.append(0) }
        if await log.lines.count != 82 || torn != 0 || log.name != "log" { bad += 1 }
    }
    return "bad \(bad)"
}
