import Foundation
import Synchronization

struct Totals {
    var names: [String] = []
    var sum = 0
}

final class Ledger: Sendable {
    let count = Mutex<Int>(1)
    let totals = Mutex(Totals())
    let flag = Mutex<Bool>(false)
    let label = "ledger"

    func bump() -> Int {
        count.withLock { value in
            value += 1
            return value
        }
    }

    func add(_ name: String, _ amount: Int) {
        totals.withLock { totals in
            totals.names.append(name)
            totals.sum += amount
        }
    }

    func summary() -> String {
        totals.withLock { "\($0.names.joined(separator: "+"))=\($0.sum)" }
    }

    func flip() -> Bool {
        flag.withLock { value in
            value = !value
            return value
        }
    }
}

final class Watcher: Sendable {
    let day = Mutex<Date?>(nil)
    let after = 9

    func set(_ seconds: Double) { day.withLock { $0 = Date(timeIntervalSince1970: seconds) } }
    func read() -> Int { day.withLock { $0.map { Int($0.timeIntervalSince1970) } ?? -1 } }
}

final class Token: Sendable {
    let name: String
    init(_ name: String) { self.name = name }
    deinit { print("gone", name) }
}

final class Keeper: Sendable {
    let token: Mutex<Token?>
    init(_ token: Token) { self.token = Mutex(token) }
    func swap(_ other: Token?) { token.withLock { $0 = other } }
}

let shared = Mutex<[Int]>([])
let hits = Atomic<Int>(0)
