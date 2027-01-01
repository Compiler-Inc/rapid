struct Money {
    var cents: Int
}

func + (a: Money, b: Money) -> Money {
    return Money(cents: a.cents + b.cents)
}
