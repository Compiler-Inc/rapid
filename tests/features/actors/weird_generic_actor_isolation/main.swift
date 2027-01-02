// Generic actor + isolated parameter + nonisolated + global actor callback
actor Vault<T: Sendable> {
    private var items: [T] = []
    func push(_ x: T) { items.append(x) }
    func popAll() -> [T] {
        let out = items
        items = []
        return out
    }
    nonisolated func tag() -> String { "vault" }
}

func inspectVault<T: Sendable>(_ v: isolated Vault<T>, extra: T) async -> Int {
    v.push(extra)
    let all = v.popAll()
    return all.count
}

@MainActor
final class UIState {
    var log: [String] = []
    func record(_ s: String) { log.append(s) }
}

@MainActor
func runUI(_ fn: @MainActor (String) -> Void) {
    fn("alpha")
    fn("beta")
}

let v = Vault<Int>()
print(v.tag())
await v.push(1)
await v.push(2)
let c = await inspectVault(v, extra: 3)
print("count=\(c)")
await v.push(99)
print("after=\(await v.popAll())")
await MainActor.run {
    let st = UIState()
    runUI { s in st.record("ui:\(s)") }
    print(st.log.joined(separator: ","))
}
