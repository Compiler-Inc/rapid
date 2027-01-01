import Layouts

func size<T>(_ value: T) -> String { "\(MemoryLayout<T>.size) \(MemoryLayout<T>.stride) \(MemoryLayout<T>.alignment)" }

func showPacked() {
    let a = tight(), b = four(), c = loose(), d = two(), e = still_two(), f = outer()
    print(size(a), a.tag, a.value)
    print(size(b), b.tag, b.value)
    print(size(c), c.tag, c.value)
    print(size(d), d.tag, d.value)
    print(size(e), e.tag, e.value)
    print(size(f), size(f.inner), f.tag, f.inner.tag, f.inner.value, f.value)
}

func showNamed() {
    let f = flags(), n = named(), o = old()
    print(size(f), f.on, f.after)
    print(n.total, n.__hidden, n.plain)
    print(o.pointee.x, o.pointee.y, twice(21))
}
