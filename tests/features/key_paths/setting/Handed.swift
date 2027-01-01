/// Which key path arrives is not known here, so the library does it.
@inline(never)
func set<Root, Value>(_ root: inout Root, _ path: WritableKeyPath<Root, Value>, to value: Value) {
    root[keyPath: path] = value
}

func setHanded() {
    var gauge = Gauge()
    set(&gauge, \.level, to: 7)
    set(&gauge, \.needle.angle, to: 3)
    print(gauge.raw, gauge.needle.angle)
}
