import class JobKit.Process
import Foundation

final class RunnerSet {
    private var items: Set<Process> = []

    func add(_ item: Process) {
        items.insert(item)
    }

    var count: Int { items.count }
}
