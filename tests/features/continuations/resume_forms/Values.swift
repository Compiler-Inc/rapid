func number() async -> Int { await withCheckedContinuation { $0.resume(returning: 42) } }
func word(_ n: Int) async -> String {
    let s = await withCheckedContinuation { c in
        c.resume(returning: "word \(n)")
    }
    return s + "!"
}
func pause() async { await withCheckedContinuation { $0.resume() } }
func pauseTwice(_ log: Log) async {
    await withCheckedContinuation { c in
        log.add("in")
        c.resume()
    }
    log.add("out")
    await withCheckedContinuation { (c: CheckedContinuation<Void, Never>) in c.resume(returning: ()) }
}
func find(_ k: String) async -> String? {
    await withCheckedContinuation { c in
        lookUp(k) { c.resume(returning: $0) }
    }
}
func lookUp(_ k: String, done: (String?) -> Void) { done(k.isEmpty ? nil : "v-" + k) }
func number(_ k: Int?) async -> Int? {
    let r: Int? = await withCheckedContinuation { (c: CheckedContinuation<Int?, Never>) in c.resume(returning: k) }
    guard let r else { return nil }
    return r + 1
}
func dig(_ k: String) async -> Int {
    guard let s = await find(k) else { return -1 }
    if let t = await find(s) { return t.count }
    return 0
}
