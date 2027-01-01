class Far: Base {
    func make() -> T { T() }
    func name() -> N { T.who() }
}
class FarSquare: Shape {
    func text() -> String { label + ", " + helper() }
}
extension Shape { func far() -> String { label + ", " + helper() } }

func runFar() {
    print(Far().make().v, Far().name(), Far().own())
    print(FarSquare().text(), Shape().far())
}
