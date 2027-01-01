import Helpers
struct Same<R: Reader> where R.Item: Decode {
    let make: (Int) -> R.Item
    init<B: Store>(_ base: B) where B.Contents == R, R.Item: Decode {
        print(base.count)
        self.make = { x in R.Item(source: .init(x: x)) }
    }
}
struct Entry: Decode {
    let source: Seed
}
struct Rows: Reader { typealias Item = Entry }
struct Table: Store { typealias Contents = Rows }
print(Same<Rows>(Table()).make(7).source.x)
