protocol Tagged {}
protocol Source: Tagged {
    associatedtype Part
}
protocol Counter {
    associatedtype Part
    func count(_ part: Part) -> Int
}
protocol Sized {
    init(size: Int)
}

extension Source where Self: Counter, Self.Part: Sized {
    func make<Part: Sized>(_ type: Part.Type, size: Int) -> Part {
        Part(size: size)
    }

    func doubled(_ n: Int) -> Int {
        func measure(_ x: Int) -> Int {
            self.count(Part(size: x))
        }
        return measure(n) + measure(n)
    }
}

struct Chunk: Sized {
    let size: Int
}
protocol Batch: Source where Part: Sized {}
extension Batch where Self: Counter, Part == Chunk {
    func fixed() -> Int { count(Chunk(size: 11)) }
}

struct Segment: Sized {
    let size: Int
    init(size: Int) { self.size = size * 3 }
}

struct Buffer: Batch, Counter {
    typealias Part = Chunk
    func count(_ part: Chunk) -> Int { part.size + 1 }
}

print(Buffer().doubled(7), Buffer().fixed())
print(Buffer().make(Segment.self, size: 8).size)
