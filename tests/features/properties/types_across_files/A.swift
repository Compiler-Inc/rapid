final class Reader {
    var twice = Settings.main.limit * 2
    var isHigh = Settings.main.limit > 10
    let sum = Step1.main.value + 1

    func isTwice(_ n: Int) -> Bool { n == twice }
}

struct Holder<T> {
    var value: T
}

func total(_ r: Reader) -> [Int] {
    let boxed = Holder(value: r.twice)
    return [boxed.value, r.sum]
}
