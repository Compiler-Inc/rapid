protocol Sample {
    associatedtype Item
    func read() -> Reading<Item>
}

class Reading<T>: Sample {
    let item: T
    init(_ item: T) { self.item = item }
    func read() -> Reading<T> { self }
}

class Stage<T>: Reading<T> {}

final class Projection<A, B, C, D, E, F, G, H, R>: Stage<R> {
    override init(_ item: R) { super.init(item) }

    init(_ a: Reading<A>, _ b: Reading<B>, _ c: Reading<C>, _ d: Reading<D>,
         _ e: Reading<E>, _ f: Reading<F>, _ g: Reading<G>, _ h: Reading<H>,
         apply: (A, B, C, D, E, F, G, H) throws -> R) rethrows {
        super.init(try apply(a.item, b.item, c.item, d.item, e.item, f.item, g.item, h.item))
    }
}

extension Reading {
    static func combine<A: Sample, B: Sample, C: Sample, D: Sample,
                         E: Sample, F: Sample, G: Sample, H: Sample>(
        _ a: A, _ b: B, _ c: C, _ d: D, _ e: E, _ f: F, _ g: G, _ h: H,
        apply: @escaping (A.Item, B.Item, C.Item, D.Item, E.Item, F.Item, G.Item, H.Item) throws -> T
    ) throws -> Reading<T> {
        return try Projection(a.read(), b.read(), c.read(), d.read(),
                              e.read(), f.read(), g.read(), h.read(), apply: apply)
    }
}

struct Snapshot<T> {
    let reading: Reading<T>

    init(_ reading: Reading<T>) { self.reading = reading }
}

func wrap<T>(_ item: T) -> Snapshot<T> {
    let value = Projection<Int, Int, Int, Int, Int, Int, Int, Int, T>(item)
    return Snapshot(value)
}
