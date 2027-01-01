func chainSignals() {
    let signal = NamedSignal()
        .observe { print("first", $0) }
        .named("ticks")
        .observe { print("second", $0 * 2) }
        .configured { $0.observe { print("third", $0 * 3) } }
    signal.send(7)
    print(signal.name)
}

func grow<V>(_ signal: Signal<V>, by handler: @escaping (V) -> Void) -> Signal<V> {
    signal.observe(handler).observe(handler)
}

func chainCounters() {
    let counter = Counter().changed { $0.note = "set" }.increased().increased()
    print(counter.count, counter.note)
}
