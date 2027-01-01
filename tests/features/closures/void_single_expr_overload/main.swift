struct Future<T> {}
struct Handle {
    func finish() -> Future<Void> { Future() }
    func finish() async throws {}
    func run() async throws {
        await withTaskCancellationHandler {
        } onCancel: {
            self.finish()
        }
    }
}
extension Handle {
    func finish() {}
}
print("ok")
