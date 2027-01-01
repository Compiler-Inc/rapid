struct Job<Value, Failure: Error> {
    let tag: Int

    init(holding value: Value) { tag = 1 }
    init(running body: @escaping () -> Result<Value, Failure>) { tag = 2 }

    func next() -> Self { self }
    func next(_ count: Int) -> Self { self }
    func flag() -> Int where Value == Bool { tag }
}

let next = Job { () -> Result<Bool, Error> in .success(true) }.next()
let flag = Job { () -> Result<Bool, Error> in .success(true) }.flag()
print(next.tag, flag)

struct Select<A, B> {
    let branch: Int
    init(_ x: A) { branch = 4 }
    init(_ x: (A, B)) { branch = 5 }
    func numbered() -> Int where B == UInt { branch }
    func finish(_ other: B) -> Int { branch }
    func finishInt(_ other: A) -> Int { branch }
}

print(Select((1, "x")).numbered(), Select((1, "x")).finish(2), Select((1, "x")).finishInt(2))
