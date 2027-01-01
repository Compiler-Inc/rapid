struct Measure<T: Numeric> {
    let units: T
}

func += <T>(lhs: Measure<T>, rhs: T) -> Measure<T> {
    Measure(units: lhs.units + rhs)
}

func offset(_ n: Int) -> Measure<Int> {
    Measure(units: n) += 3
}

func read(_ m: Measure<Int>) -> Int { m.units }
func accept(_ value: ()) {}
