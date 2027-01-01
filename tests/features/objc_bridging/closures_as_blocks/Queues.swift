import Dispatch
import Foundation

final class Counter: @unchecked Sendable {
    private let queue = DispatchQueue(label: "counter")
    private var value = 0
    func add(_ n: Int) { queue.async { self.value += n } }
    func addWeakly(_ n: Int) { queue.async { [weak self] in self?.value += n } }
    func current() -> Int { queue.sync { value } }
    func waited() -> Int {
        let done = DispatchSemaphore(value: 0)
        queue.asyncAfter(deadline: .now() + 0.01) { done.signal() }
        done.wait()
        return current()
    }
    func item() -> DispatchWorkItem { DispatchWorkItem { self.value *= 2 } }
    func run(_ item: DispatchWorkItem) { queue.async(execute: item) }
    func run(_ work: @escaping @Sendable () -> Void) { queue.async(execute: work) }
}

func grouped(_ names: [String]) -> Int {
    let group = DispatchGroup(), counter = Counter()
    for name in names { DispatchQueue.global().async(group: group) { counter.add(name.count) } }
    group.wait()
    return counter.current()
}
