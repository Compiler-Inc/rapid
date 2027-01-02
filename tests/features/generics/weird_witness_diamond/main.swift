// Diamond protocol inheritance, default vs override vs constrained extension
protocol Root {
    func id() -> String
}
extension Root {
    func id() -> String { "Root" }
    func viaDefault() -> String { "def:\(id())" }
}
protocol Left: Root {}
protocol Right: Root {}
extension Left {
    func id() -> String { "Left" }
}
extension Right {
    func id() -> String { "Right" }
}
protocol Bottom: Left, Right {}
struct Concrete: Bottom {
    func id() -> String { "Concrete" }
}
struct Uncustom: Root {
    var n: Int
}

func callRoot<T: Root>(_ x: T) -> String { "\(x.id())|\(x.viaDefault())" }
func callExist(_ x: any Root) -> String { "\(x.id())|\(x.viaDefault())" }

let c = Concrete()
let u = Uncustom(n: 5)
print(callRoot(c), callExist(c))
print(callRoot(u), callExist(u))
print(c.id(), c.viaDefault(), u.id(), u.viaDefault())
