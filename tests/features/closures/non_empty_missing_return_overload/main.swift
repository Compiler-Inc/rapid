struct Future<T> {}
protocol Context {}
protocol Item {}
protocol SyncHandler { func handle(_ item: any Item, on ctx: any Context) async throws }
protocol AsyncHandler { func handle(_ item: any Item, on ctx: any Context) async throws }
struct SyncImpl: SyncHandler { func handle(_ item: any Item, on ctx: any Context) async throws {} }
struct AsyncImpl: AsyncHandler { func handle(_ item: any Item, on ctx: any Context) async throws {} }
struct Pipeline {
    func wrap<T: Item>(_ t: T.Type, _ body: @escaping @Sendable (Int, T, any Context) throws -> Future<Void>) -> any SyncHandler { SyncImpl() }
    func wrap<T: Item>(_ t: T.Type, _ body: @escaping @Sendable (Int, T, any Context) async throws -> Void) -> any AsyncHandler { AsyncImpl() }
}
func run<T: Item>(_ p: Pipeline, _ item: T, _ ctx: any Context) async throws {
    try await p.wrap(T.self) { _, model, _ in
        let _ = model
    }.handle(item, on: ctx)
}
print("ok")
