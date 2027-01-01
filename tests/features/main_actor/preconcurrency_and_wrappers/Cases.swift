import Foundation

@propertyWrapper
struct Boxed<T> {
    var wrappedValue: T
    init(wrappedValue: T) { self.wrappedValue = wrappedValue }
}

@MainActor
final class Store {
    static var shared = Store()
    var total = 10
    init() {}
}

@MainActor
struct Panel {
    @Boxed var store: Store = Store.shared
    func read() -> Int { store.total }
}

@MainActor
final class Listener {
    var hits = 0

    func listenAndPost() -> Int {
        let name = Notification.Name("preconcurrency_and_wrappers.ping")
        let token = NotificationCenter.default.addObserver(forName: name, object: nil, queue: nil) { _ in
            self.hits += 3
        }
        NotificationCenter.default.post(name: name, object: nil)
        NotificationCenter.default.removeObserver(token)
        return hits
    }

    func scheduleLater() {
        _ = Timer.scheduledTimer(withTimeInterval: 60.0, repeats: false) { _ in
            _ = self.hits
        }
        RunLoop.main.perform {
            _ = self.hits
        }
    }
}
