let measure = Measure(exact: 2.75, rough: 2.5, tag: -9)
print(measure.gap, gapAfterScaling(measure), measure.scaled(by: -2).rough, measure.tag)
for value in [2.5, -2.5, 3.5, -0.75, 7] {
    print(value, rounded(value))
}
print(average([1.5, -4, 10, 0.25]), average([0.1, 0.2]))
print(floatAverage(1, 2.5, 4), floatAverage(0.1, 0.2, 0.3))
print(leftOver(7.5, 2), leftOver(-7.5, 2))
print(1e100, 1.0 / 3, Float(1) / 3, Double.leastNonzeroMagnitude)
