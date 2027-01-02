import Foundation

enum IssueKind { case missing }

struct Api {
    func page(a: String?, b: String?) async throws -> URL {
        URL(string: "https://example.com/\(a ?? "none")")!
    }
    func billing() async -> URL? {
        URL(string: "https://example.com/billing")
    }
}

@MainActor
final class Controller {
    let api = Api()
    var saved: String = ""
    func dispatch<Target: AnyObject, Value: Sendable>(
        key: String,
        target: Target,
        _ work: @escaping @MainActor () async throws -> Value,
        onSuccess: @escaping (Target) -> @MainActor (Value) -> Void,
        onError: ((Target) -> @MainActor (any Error) -> Void)? = nil
    ) async {
        _ = key
        do {
            let value = try await work()
            onSuccess(target)(value)
        } catch {
            onError?(target)(error)
        }
    }
    func start(_ a: String?, _ b: String?) async {
        await dispatch(
            key: "open",
            target: self,
            { [a, b] in try await self.api.page(a: a, b: b) },
            onSuccess: Controller.show,
            onError: Controller.handleError
        )
    }
    func startBilling() async {
        await dispatch(
            key: "billing",
            target: self,
            {
                guard let page = await self.api.billing() else {
                    throw URLError(.unsupportedURL)
                }
                return page
            },
            onSuccess: Controller.show,
            onError: Controller.handleError
        )
    }
    private func handleError(_ error: any Error) { saved = "error" }
    private func show(_ issue: IssueKind) { saved = "issue" }
    private func show(_ url: URL) { saved = url.absoluteString }
}

let c = Controller()
await c.start("ok", nil)
print(c.saved)
await c.startBilling()
print(c.saved)
