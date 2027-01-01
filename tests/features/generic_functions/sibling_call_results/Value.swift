struct Value<Key, Payload> {
    let number: Int
}

struct Source<Key> {
    let number: Int
    func value<T>() -> Value<Key, T> {
        Value(number: number)
    }
}

func makeValue<A, B>() -> Value<A, B> {
    Value(number: 7)
}

func measure<K, V>(_ seed: Value<K, V>, _ source: Source<K>) {
    let forward = [seed, source.value()]
    let reverse = [makeValue(), seed]
    let table = [0: source.value(), 1: seed]
    print(forward[0].number, forward[1].number)
    print(reverse[0].number, reverse[1].number)
    print(table[0]!.number, table[1]!.number)
}

struct Slot<Key>: Hashable {
    let index: Int
}

func nextSlot<T>() -> Slot<T> {
    Slot(index: 1)
}

func numbered<T>(_ n: Int) -> Value<Int, T> {
    Value(number: n)
}
