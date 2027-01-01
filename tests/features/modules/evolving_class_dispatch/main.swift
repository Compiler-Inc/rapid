import Objects
final class Child: Counter {
    override func result() -> Int { super.result() * 3 }
}

func update(_ x: inout Int) { x += 2 }
func inspect(_ counter: Counter) {
    update(&counter.value)
    print(counter.value, counter.result(), counter.adjusted())
}
inspect(Counter())
inspect(Child())
