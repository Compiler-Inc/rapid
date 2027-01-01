final class Dispatcher {
    struct Event {
        let name: String
        let payload: Any?
        var hops: Int = 1
    }

    typealias Handler = (Event) -> Bool

    private struct Entry {
        let id: Int
        let handler: Handler
    }

    private var entries: [String: [Entry]] = [:]
    private var nextID = 100

    func on(_ name: String, _ handler: @escaping Handler) -> Int {
        nextID += 1
        entries[name, default: []].append(Entry(id: nextID, handler: handler))
        return nextID
    }

    func off(_ id: Int) {
        for name in entries.keys.sorted() {
            entries[name]?.removeAll { $0.id == id }
        }
    }

    func emit(_ name: String, _ payload: Any? = nil) -> Int {
        var event = Event(name: name, payload: payload)
        var handled = 0
        for entry in entries[name] ?? [] {
            if entry.handler(event) { handled += 1 }
            event.hops += 1
        }
        return handled
    }
}
