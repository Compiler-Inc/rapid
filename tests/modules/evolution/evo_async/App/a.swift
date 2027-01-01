import Lib
struct S: Source { let v: Int; func next() async throws -> Int { v } }
final class L: Loader { override func load() async -> String { await super.load() + "+app" } }
@main struct M { static func main() async throws { let c = Counter(); print(await c.add(2), await c.add(3), await c.n)
  print(try await pull(S(v: 8))); let l: Loader = L(); print(await l.load()) } }
