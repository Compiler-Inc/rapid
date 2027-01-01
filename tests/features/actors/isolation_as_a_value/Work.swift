/// `#isolation` as a value, an argument and a default value.
func here(_ a: isolated (any Actor)? = #isolation) -> Bool { a != nil }
func same<T: Sendable>(_ a: isolated (any Actor)? = #isolation, _ body: () async -> T) async -> T { await body() }
func which(isolation: isolated (any Actor)? = #isolation) async -> String { await Task.yield(); return isolation === MainActor.shared ? "main" : isolation == nil ? "none" : "\(type(of: isolation!))" }
actor Shop { var n = 1
    func go() async -> Int { let k = await same { n += 1; await Task.yield(); return n }; return here() ? k : -1 }
    func ask() async -> String { await which() }
    func tell() async -> String { await which(isolation: #isolation) + (await which(isolation: self)) + (await which(isolation: nil)) }
    func value() -> Bool { let a: (any Actor)? = #isolation; return a === self } }
@MainActor func onMain() async -> Bool { await same { MainActor.assertIsolated(); return here() } }
@MainActor func main1() async -> String { await which() + (await which(isolation: #isolation)) }
nonisolated func value() -> Bool { let a: (any Actor)? = #isolation; return a == nil }
nonisolated(nonsending) func near() async -> String { await which() }

public func values() async -> [String] {
    let shop = Shop()
    return ["\(await shop.go())", "\(await onMain())", "\(here())", await shop.ask(), await shop.tell(), "\(await shop.value()) \(value())",
            await main1(), await near()]
}
@MainActor public func fromMain() async -> String { await near() }
