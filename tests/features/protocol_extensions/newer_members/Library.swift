import Foundation

struct Countdown: Collection {
    var startIndex: Int { 0 }
    var endIndex: Int { 3 }
    subscript(i: Int) -> Int { 3 - i }
    func index(after i: Int) -> Int { i + 1 }
    @available(macOS 99, iOS 99, *) var isEmpty: Bool { true }
    @available(macOS 99, iOS 99, *) func distance(from a: Int, to b: Int) -> Int { 70 }
}

struct Failure: LocalizedError {
    @available(macOS 99, iOS 99, *) var errorDescription: String? { "own description" }
    var failureReason: String? { "own reason" }
}

struct Level: Comparable {
    var height: Int
    static func < (a: Level, b: Level) -> Bool { a.height < b.height }
    @available(macOS 99, iOS 99, *) static func > (a: Level, b: Level) -> Bool { false }
}

/// The conformance is newer as well: the own member is there wherever it is.
struct Plain {
    @available(macOS 99, iOS 99, *) var errorDescription: String? { "own" }
}
@available(macOS 99, iOS 99, *) extension Plain: LocalizedError {}
