// Inits of types on the main actor that run elsewhere: from language mode 6 on they leave out the initial values that need it.
nonisolated(unsafe) var log: [String] = []
func take(_ what: String) { print(what, log); log = [] }
func plain(_ n: Int) -> Int { log.append("plain \(n)"); return n }
@MainActor func onMain(_ n: Int) -> Int { log.append("onMain \(n)"); return n }

@MainActor class Box {
    var a: Int = onMain(1)
    var b: Int = plain(2)
    var c = [1, 2]
    init() {}
    nonisolated init(free: Int) { a = free }
}
@MainActor final class Holder {
    let later: @MainActor () -> Int = { onMain(31) }
    let other: () -> Int = { 3 }
    var sum = { onMain(4) }() + 1
    init() {}
    nonisolated init(free: Int) {
        sum = free
    }
}
@MainActor struct Pair {
    var a = onMain(5)
    var b = plain(6)
    init() {}
    nonisolated init(free: Int) { a = free }
}
@MainActor final class Sub: Box {
    var z: Int = onMain(9)
    let k = "k"
    override init() { super.init() }
    nonisolated override init(free: Int) { z = free + 1; super.init(free: free) }
}
