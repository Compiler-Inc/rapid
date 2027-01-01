struct Page: Resource {
    func name() -> String { return "page" }
    func load() async throws -> Int { return 12 }
    var open: Bool { return true }
    func reset() throws { print("reset") }
}

final class Holder: Shared {
    var content = 3
}

func grow<S: Shared>(_ shared: S) -> S.Content where S.Content == Int {
    shared.content += 1
    return shared.content
}

let resource: any Resource = Page()
print(resource.name(), try await resource.load(), resource.open)
try resource.reset()
let root: any Root = resource
print(root.name(), root is any Loadable, root is any Closable)
print(grow(Holder()))
