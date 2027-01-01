protocol Source<Output, Failure> {
    associatedtype Output
    associatedtype Failure: Error
    func pull(_ step: Int) throws(Failure) -> Output
    func fold<T>(_ start: T, _ next: (T, Output) -> T) throws(Failure) -> T
}

enum Dry: Error { case dry(Int), sealed }

struct Report: Error { var place: String; var depth: Int; var tries: [Int] }

struct Well: Source {
    var depth: Int
    func pull(_ step: Int) throws(Dry) -> Int {
        if depth > 9 { throw .dry(depth + step) }
        return depth * step
    }
    func fold<T>(_ start: T, _ next: (T, Int) -> T) throws(Dry) -> T {
        if depth > 20 { throw .sealed }
        return next(next(start, depth), 1)
    }
}

struct Constant<Value>: Source {
    var value: Value
    func pull(_ step: Int) throws(Never) -> Value { value }
    func fold<T>(_ start: T, _ next: (T, Value) -> T) throws(Never) -> T { next(start, value) }
}

final class Archive: Source {
    let name: String
    init(name: String) { self.name = name }
    func pull(_ step: Int) throws(Report) -> String {
        if step > name.count { throw Report(place: name, depth: step, tries: [step, step + 1]) }
        return String(name.prefix(step))
    }
    func fold<T>(_ start: T, _ next: (T, String) -> T) throws(Report) -> T {
        throw Report(place: "fold", depth: 0, tries: [])
    }
}

protocol Fetcher: Sendable {
    associatedtype Value: Sendable
    associatedtype Failure: Error
    func fetch(_ id: Int) async throws(Failure) -> Value
}

struct Names: Fetcher {
    func fetch(_ id: Int) async throws(Report) -> String {
        if id < 0 { throw Report(place: "names", depth: id, tries: [id]) }
        await Task.yield()
        return "n\(id)"
    }
}

actor Cached<F: Fetcher>: Fetcher {
    private var seen: [Int: F.Value] = [:]
    private(set) var hits = 0
    let base: F
    init(_ base: F) { self.base = base }
    func fetch(_ id: Int) async throws(F.Failure) -> F.Value {
        if let value = seen[id] {
            hits += 1
            return value
        }
        let value = try await base.fetch(id)
        seen[id] = value
        return value
    }
}
