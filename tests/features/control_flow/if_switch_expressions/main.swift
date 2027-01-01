for value in [4, 5, 10, 99, 100] {
    let found = level(for: value)
    print(value, found.rawValue, label(found))
    print(weight(found, doubled: false), weight(found, doubled: true))
}
var gauge = Gauge(value: -7)
for _ in 0..<5 {
    print(gauge.value, gauge.clamped, gauge.summary)
    gauge.step()
}
