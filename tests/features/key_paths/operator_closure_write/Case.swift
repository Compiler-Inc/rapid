final class KPBox {
    var value: Int
    init(value: Int) { self.value = value }
}

func runKeyPathInOperator(_ x: Int) -> Int {
    let a = 0 &- ({ () -> Int in
        let b = KPBox(value: x)
        b[keyPath: \KPBox.value] = x &* 2
        return b[keyPath: \KPBox.value]
    }())
    let c = (Optional<Int>.none ?? ({ () -> Int in
        let b = KPBox(value: x)
        b[keyPath: \KPBox.value] &+= 5
        return b.value
    }()))
    let d = ({ () -> Int in
        let b = KPBox(value: x)
        b[keyPath: \KPBox.value] = x &+ 1
        return b[keyPath: \KPBox.value]
    }()) &+ ({ () -> Int in
        let b = KPBox(value: 3)
        b[keyPath: \KPBox.value] &+= x
        return b.value
    }())
    return a &+ c &+ d
}

func run() {
    print(runKeyPathInOperator(4))
    print(runKeyPathInOperator(10))
}
