// Two calls of one function hand out one type if their arguments have the same types, also where these are literals.
func boxed<Value: Equatable>(_ value: Value) -> some Equatable { [value] }
func numbers() -> some Collection<Int> { [1, 2, 3] }
func firstNumbers(_ n: Int) -> some Collection<Int> { numbers().prefix(n) }

struct Keys<Owner: Hashable> {
    func key<Name: Hashable>(_ name: Name) -> some Hashable { [AnyHashable(name)] }
}

func pick<T>(_ first: T, _ second: T) -> T { second }

func compare() -> [Bool] {
    let list = [boxed(1), boxed(2)]
    let n = 1
    return [boxed(1) == boxed(1), boxed("a") != boxed("b"), boxed(n) == boxed(2), list[0] == list[1],
            boxed(2.5) == boxed(2), pick(boxed(1), boxed(3)) == boxed(3)]
}

func choose(_ first: Bool) -> Bool { (first ? boxed(1) : boxed(2)) == boxed(1) }
func countKeys() -> Int { Set([Keys<Int>().key(1), Keys<Int>().key(1), Keys<Int>().key(2)]).count }
