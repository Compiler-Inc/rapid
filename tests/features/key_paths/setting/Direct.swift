/// The setter of the last part is called and nothing is read before, as in `gauge.level = 2`.
func setDirectly() {
    var gauge = Gauge()
    gauge[keyPath: \.remote] = 1
    gauge[keyPath: \.level] = 2
    gauge[keyPath: \.inner.scaled] = 30
    gauge[keyPath: \.inner.angle] = 4
    print(gauge.needle.angle, gauge.raw)

    let panel = Panel()
    panel[keyPath: \.gauge.level] = 5
    panel[keyPath: \.total] = 6
    panel[keyPath: \.spare!] = 8
    panel[keyPath: \.pair.1] = 9
    panel[keyPath: \.watched] = 10
    panel[keyPath: \.gauge.remote] = 11
    print(panel.spare as Any, panel.pair, panel.gauge.raw)

    let known = \Panel.total
    panel[keyPath: known] = 12
    panel[keyPath: \.total] += 1
}
