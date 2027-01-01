protocol P1 {}
protocol P2 {}
struct Alpha: P1, P2 {
    let label: String
}
struct Beta: P2 {}
struct Gamma: P2 {}

struct Collector {
    var picked = 0
    var text = ""
    mutating func add<T: P1 & P2>(_ value: T) { picked = 1 }
    mutating func add<T: P1>(_ value: T) { picked = 2 }
    mutating func add<T: P2>(_ value: T) { picked = 3 }
    mutating func add<T>(_ value: T) { picked = 4 }
}

func produce() -> Alpha { Alpha(label: "alpha") }
func produce() -> Beta { Beta() }
func produce() -> Gamma { Gamma() }

var c = Collector()
c.add(produce())
print(c.picked)
