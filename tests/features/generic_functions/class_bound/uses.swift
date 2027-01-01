// The members of a generic class, on a parameter that has to be this class or one below it.
func replace<T, C: Node<T>>(_ c: C, by t: T) -> String {
    c.put(t)
    return c.label() + " \(c.value)"
}

func mapped<T, C: Node<T>>(_ c: C) -> Int { c.map { _ in 3 } }

func append<A, C: Row<A>>(_ c: C, _ a: A) -> Int {
    c.value.append(a)
    return c.value.count
}

func bump<C: Node<Int>>(_ c: C) -> Int {
    c.value += 1
    return c.value + (c.next?.value ?? 0)
}

struct Hold<T, C: Node<T>> {
    var node: C
    init(_ node: C) { self.node = node }
    var value: T {
        get { node.value }
        nonmutating set { node.value = newValue }
    }
}
