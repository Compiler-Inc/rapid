struct Holder<T> {
    typealias Tag = String
    var value: T
}

extension Holder where T: Equatable {
    typealias Pair = (String, Int)
}

func makeTag() -> Holder.Tag {
    return "ok"
}

func makePair() -> Holder.Pair {
    return ("p", 2)
}

func run() {
    let t = makeTag()
    let p = makePair()
    print(t, p.0, p.1)
}
