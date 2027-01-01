protocol Widget {
    associatedtype Tag: Equatable
    var score: Int { get }
    var tag: Tag { get }
}

struct Leaf: Widget {
    let score: Int
    var tag: Int { score + 1 }
}

struct Box<Content: Widget>: Widget {
    let content: Content
    let pad: Int
    var score: Int { content.score + pad }
    var tag: Content.Tag { content.tag }
}

struct Pair<A, B> {
    let first: A
    let second: B
}

extension Pair: Widget where A: Widget, B: Widget {
    var score: Int { first.score + second.score }
    var tag: B.Tag { second.tag }
}

struct Trio<A: Widget, B: Widget, C: Widget>: Widget {
    let a: A
    let b: B
    let c: C
    var score: Int { a.score + b.score + c.score }
    var tag: C.Tag { c.tag }
}

struct SubA: Widget {
    let n: Int
    var body: some Widget {
        Box(content: Leaf(score: n), pad: 2)
    }
    var score: Int { body.score }
    var tag: Int { 1 }
}

struct SubB: Widget {
    let n: Int
    var body: some Widget {
        Pair(first: SubA(n: n).body, second: Box(content: Leaf(score: n + 3), pad: 1))
    }
    var score: Int { body.score }
    var tag: Int { 2 }
}

struct SubC<T: Widget>: Widget {
    let inner: T
    var body: some Widget {
        Box(content: Pair(first: inner, second: SubB(n: 4).body), pad: 5)
    }
    var score: Int { body.score }
    var tag: Int { 3 }
}

func render<W: Widget>(_ w: W) -> String {
    "\(w.score):\(MemoryLayout<W>.size):\(w.tag == w.tag)"
}
