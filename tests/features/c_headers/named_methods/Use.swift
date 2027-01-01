import NamedMethods

func runNamedMethods() -> String {
    let h = CounterHandle.create(start: 10)
    h.add(delta: 5)
    h.add(delta: 7)
    let v = h.value()
    h.destroy()
    return "\(v)"
}
