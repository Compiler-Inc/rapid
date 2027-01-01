actor Log {
    var lines: [String] = []
    var open = true
    func add(_ s: String) { lines.append(s) }
    func loosely() -> Int { let f = { [unowned self] in self.lines.count }; return f() }
    func looselyLater() async -> [String] {
        let f = { [unowned self] () async -> Int in
            self.add("a")
            await Task.yield()
            self.add("b")
            let inner = { () async -> Int in await Task.yield(); self.add("c"); return self.lines.count }
            return await inner()
        }
        let n = await f()
        return lines + ["\(n)"]
    }
    func unmanaged() async -> Int {
        let f = { [unowned(unsafe) self] () async -> Int in await Task.yield(); return self.lines.count }
        return await f() * 10
    }
}
func make(_ name: String, _ log: Log) async -> Log { await log.add("make " + name); return Log() }
func say(_ name: String, _ log: Log) async -> String { await log.add("say " + name); return name }
func write(_ text: String, _ count: Int = 2, on log: isolated Log, _ last: String) -> Int {
    for _ in 0..<count { log.lines.append(text + last) }
    return log.lines.count
}
func change(_ n: inout Int, _ words: String..., on log: isolated Log) -> Int {
    n += words.count
    log.lines += words
    return log.lines.count
}
struct Writer {
    let name: String
    func write(_ text: String, on log: isolated Log) -> String { log.lines.append(text); return "\(name) \(log.lines)" }
}
func writer(_ log: Log) async -> Writer { await log.add("writer"); return Writer(name: "w") }
func isShort(_ log: isolated Log) -> Bool { log.open && log.lines.count < 3 && (log.lines.isEmpty || log.lines[0] != "x") }
func lazily(_ log: isolated Log, _ value: @autoclosure () async -> Int) async -> Int { await value() + log.lines.count * 100 }
func countLazily(_ log: isolated Log) async -> Int { await lazily(log, await log.unmanaged() + log.lines.count) }
func order() async -> [String] {
    let all = Log()
    var n = 1
    let a = await write(say("x", all), on: make("one", all), say("y", all))
    let b = await write(say("z", all), 3, on: make("two", all), "!")
    let c = await change(&n, say("p", all), say("q", all), on: make("three", all))
    let d = await writer(all).write(say("t", all), on: make("four", all))
    return await all.lines + ["\(a) \(b) \(c) \(n)", d]
}
