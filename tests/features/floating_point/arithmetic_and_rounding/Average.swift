func average(_ values: [Double]) -> Double {
    var sum = 0.0
    for value in values {
        sum += value
    }
    return sum / Double(values.count)
}

func floatAverage(_ a: Float, _ b: Float, _ c: Float) -> Float {
    return (a + b + c) / 3
}

func leftOver(_ a: Double, _ b: Double) -> Double {
    return a.truncatingRemainder(dividingBy: b)
}

func gapAfterScaling(_ measure: Measure) -> Double {
    return measure.scaled(by: 4).gap
}
