/// Only classes have this protocol, so a setter leaves the variable alone.
func change<C: Counting>(_ counter: C) {
    let count: ReferenceWritableKeyPath<C, Int> = \.count
    counter[keyPath: count] = 5
    counter[keyPath: \.doubled] = 20
    print(counter.count)
    let step = \C.[3]
    counter[keyPath: step] = 10
    print(counter.count, step == \C.[3])
}
