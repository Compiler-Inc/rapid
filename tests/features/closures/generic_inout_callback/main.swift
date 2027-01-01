func run(_ step: Int) {
    var op: (Int) -> Int = { $0 + step }
    let second: (Int) -> Int = { $0 * step }
    let first = try! replace(&op, with: second, thenThrow: false)
    print(first(4), op(4))
    do {
        _ = try replace(&op, with: first, thenThrow: true)
    } catch {
        print("caught")
    }
    print(op(4))
}

run(3)
let counter = Counter()
clear(counter)
print(counter.released)
