import Foundation

// Protocols of the module that refine one of a library, and types whose members are derived.
protocol Described: LocalizedError {
    var code: Int { get }
}

protocol Tagged: Described, CustomStringConvertible {
    associatedtype Tag: Hashable
    var tag: Tag { get }
}

struct Missing: Described, Equatable {
    let code: Int
    var errorDescription: String? { "missing \(code)" }
}

enum Broken: Described, Hashable {
    case wire, plug
    var code: Int { self == .wire ? 1 : 2 }
}

struct Labelled<Tag: Hashable>: Tagged, Hashable {
    let code: Int
    let tag: Tag
    var description: String { "\(code)/\(tag)" }
}
