final class Weighted: Counter {
    override func score() -> Int { (current ?? 0) * 3 }
}

@inline(never)
func tally(_ c: Counter) {
    print(c.current ?? 0, c.score())
    c.set(6)
    print(c.current ?? 0, c.score())
}

tally(Counter())
tally(Weighted())
