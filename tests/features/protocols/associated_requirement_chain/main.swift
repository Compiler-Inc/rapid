protocol Source {
    associatedtype Item
    var item: Item { get }
}

struct Sample<T>: Source {
    let item: T
}

struct Group<A, B, C> {
    let first: A
    let second: B
    let third: C
}

extension Group: Source where A: Source, B: Source, C: Source, A.Item == B.Item, B.Item == C.Item {
    typealias Item = A.Item
    var item: Item { third.item }
}

func read<S: Source>(_ source: S) -> S.Item { source.item }

let group = Group(first: Sample(item: 2), second: Sample(item: 5), third: Sample(item: 9))
print(read(group))
