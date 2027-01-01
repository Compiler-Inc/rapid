import Foundation

/// A name of C is a struct around an object.
struct Entry {
    var key: FileAttributeKey
    var count: Int
    var more: URLResourceKey?
    var note: Notification.Name
}

enum Source {
    case file(FileAttributeKey)
    case both(URLResourceKey, Entry)
    case domain(URLError.Code)
    case none
}

final class Shelf {
    var entries: [Entry] = []
    var last: Entry?
    var source = Source.none
    var name: Notification.Name

    init(name: Notification.Name) { self.name = name }

    func put(_ e: Entry) {
        entries.append(e)
        last = e
        source = .file(e.key)
    }
}

struct Pair<A, B> {
    var a: A
    var b: B
}

func twice<T>(_ t: T) -> [T] { [t, t] }

func text(_ s: Source) -> String {
    switch s {
    case .file(let k): "file \(k.rawValue)"
    case .both(let k, let e): "both \(k.rawValue) \(e.key.rawValue) \(e.count) \(e.more?.rawValue ?? "-")"
    case .domain(let c): "domain \(c.rawValue)"
    case .none: "none"
    }
}
