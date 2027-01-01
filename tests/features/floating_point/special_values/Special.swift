func quotient(_ a: Double, _ b: Double) -> Double {
    return a / b
}

func kind(_ value: Double) -> String {
    if value.isNaN {
        return "nan"
    }
    if value.isInfinite {
        return value < 0 ? "-infinity" : "+infinity"
    }
    if value.isZero {
        return value.sign == .minus ? "-zero" : "+zero"
    }
    return value.isNormal ? "normal" : "subnormal"
}

func comparisons(_ a: Double, _ b: Double) -> [Bool] {
    return [a < b, a <= b, a == b, a != b, a >= b, a > b]
}
