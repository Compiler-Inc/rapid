func scale<T: Scalable>(_ value: T, _ by: T.Factor) -> T {
    return value * by
}

func grow(_ length: Length, _ by: Double) -> Length {
    return scale(length, by)
}
