import Foundation

protocol Refined: Sent {}

extension Refined {
    func place() async -> Bool { onMain() }
}

struct Note: Refined {
    nonisolated init() {}
    func own() async -> Bool { onMain() }
}

final class Node: NSObject, Sent {
    nonisolated override init() { super.init() }
    func place() async -> Bool { onMain() }
}

class Leaf: Root, @unchecked Sendable {}

extension Leaf {
    func place() async -> Bool { onMain() }
}

enum Fault: Error {
    case broken
    func place() async -> Bool { onMain() }
}

extension CancellationError {
    func place() async -> Bool { onMain() }
}

extension String {
    func place() async -> Bool { onMain() }
}
