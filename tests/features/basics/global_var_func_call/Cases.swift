struct Bucket {
    enum Kind: Int { case first, second }
    static func values(_ kind: Kind) -> some Sequence<Int> {
        items(kind)
    }
}

let items = 42

func items(_ kind: Bucket.Kind) -> some RandomAccessCollection<Int> {
    switch kind {
    case .first: return [1, 2, 3]
    case .second: return [4, 5]
    }
}
