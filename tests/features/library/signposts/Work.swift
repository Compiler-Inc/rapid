import os

let poster = OSSignposter(subsystem: "tests.signposts", category: "new")
let log = OSLog(subsystem: "tests.signposts", category: "old")

struct Timer {
    let poster: OSSignposter
    func time<T>(_ n: Int, _ work: () throws -> T) rethrows -> T {
        let state = poster.beginInterval("time", id: poster.makeSignpostID(), "n \(n) \(n > 3 ? "big" : "small", privacy: .public)")
        defer { poster.endInterval("time", state, "end \(n, privacy: .public)%") }
        return try work()
    }
}

/* Each of these stops the program unless the compiler has made a constant of the format of its message. */
func all(_ n: Int, _ name: String) {
    poster.emitEvent("plain")
    poster.emitEvent("message", "v \(n) \(name, privacy: .public) 100%")
    poster.emitEvent("literal", id: poster.makeSignpostID(from: log), "literal")
    print(Timer(poster: poster).time(n) { n * 2 })
    let one = poster.beginAnimationInterval("one")
    poster.endInterval("one", one)
    let two = poster.beginAnimationInterval("two", id: .exclusive, "a \(n)")
    poster.endInterval("two", two, "done")
    print(poster.withIntervalSignpost("with", id: .exclusive, "w \(n)") { n + 1 })
    poster.withIntervalSignpost("bare") { print("bare") }
    os_signpost(.begin, log: log, name: "o")
    os_signpost(.end, log: log, name: "o", "%d", n)
}

actor Counter {
    let own = poster
    func go(_ n: Int) { own.emitEvent("actor", "\(n)") }
}

func later(_ n: Int) async {
    let state = poster.beginInterval("later", "\(n)")
    await Counter().go(n)
    poster.endInterval("later", state)
    print("later")
}
