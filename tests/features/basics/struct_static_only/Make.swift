func feetOf(_ converter: Convert) -> Double {
    return Convert.feet(2)
}

func madeElsewhere() -> Double {
    return feetOf(Convert()) + 6
}
