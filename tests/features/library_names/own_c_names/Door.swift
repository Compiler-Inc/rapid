import Foundation

/// Members with the names of C functions and variables of the system.
final class Door {
    static let time = "noon"
    static func index(_ word: String) -> String { "index of \(word)" }

    var signal = 3
    var stat: String? = "shut"
    var log: [String] = []

    func open(_ how: String) -> String { "open " + how }
    func close() -> String { "close \(signal)" }
    func select(_ n: Int) -> Int { n + signal }
    func wait(_ n: Int) -> Int { n * 10 }

    func use() -> [String] {
        signal = select(4)
        log.append(open("wide"))
        log.append(close())
        log += [1, 2].map(wait).map { "\($0)" }
        return log + [stat ?? "none"]
    }

    struct Bell {
        var sound: String { time + " " + index("bell") }
    }
}
