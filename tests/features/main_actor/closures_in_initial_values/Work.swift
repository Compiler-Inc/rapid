import Foundation
/// In language mode 6 an async closure in the initial value of a variable of the main actor runs on no actor. In language
/// mode 5 it runs on the main actor.
func isMain() -> Bool { pthread_main_np() == 1 }
func keep(_ f: @escaping () async -> Bool) -> () async -> Bool { f }
func keepSendable(_ f: @escaping @Sendable () async -> Bool) -> () async -> Bool { f }
@preconcurrency func keepOlder(_ f: @escaping @Sendable () async -> Bool) -> () async -> Bool { f }
@MainActor func name() -> String { "main actor \(isMain())" }

@MainActor final class Screen {
    var task = Task { isMain() }
    var named = Task { await name() }
    var kept = keep { isMain() }
    var sent = keepSendable { isMain() }
    let plain: () async -> Bool = { isMain() }
    let marked: @MainActor () async -> Bool = { isMain() }
    static let shared = Task { await name() }
    lazy var late = Task { isMain() }
    var count = 0
    func older() -> () async -> Bool { keepOlder { isMain() } }
    func inside() -> Task<Bool, Never> { Task { isMain() } }
    func counted() async -> [Int] {
        var stream = AsyncStream(unfolding: { await self.next() }).makeAsyncIterator(), all: [Int] = []
        while let one = await stream.next() { all.append(one) }
        return all
    }
    func next() -> Int? { count += 1; return count < 4 ? count : nil }
}
@MainActor let top = Task { await name() }

@MainActor public func report() async -> [String] {
    let screen = Screen()
    return ["\(await screen.task.value)", await screen.named.value, "\(await screen.kept())", "\(await screen.sent())",
            "\(await screen.plain())", "\(await screen.marked())", await Screen.shared.value, "\(await screen.late.value)",
            "\(await screen.older()())", "\(await screen.inside().value)", "\(await screen.counted())", await top.value]
}
