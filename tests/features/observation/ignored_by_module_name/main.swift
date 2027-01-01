func run() {
    let m = Meter()
    print(changes({ _ = m.value }, after: { m.value = 2 }), changes({ _ = m.text }, after: { m.value = 3 }))
    print(changes({ _ = m.reads }, after: { m.reads += 1 }), changes({ _ = m.notes }, after: { m.notes.append("a") }))
    print(m.text, m.reads, m.notes, m.unit, Meter.made)
}
run()
