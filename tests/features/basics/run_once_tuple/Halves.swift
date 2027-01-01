let (left, right) = halves(9)

func halves(_ n: Int) -> (Int, Int) {
    print("made halves")
    return (n / 2, n - n / 2)
}

func both() -> Int { return left * 10 + right }
