public actor Counter { public private(set) var n = 0; public init() {}; public func add(_ k: Int) -> Int { n += k; return n } }
public protocol Source { func next() async throws -> Int }
open class Loader { public init() {}; open func load() async -> String { "lib" } }
public func pull(_ s: some Source) async throws -> Int { try await s.next() }
