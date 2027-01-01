let label = "outer label"
func helper() -> String { "outer helper" }
func pick(_ i: Int) -> String { "outer \(i)" }

class Shape {
    private var label = "shape label"
    private func helper() -> String { "shape helper" }
    private static func pick(_ i: Int) -> String { "shape \(i)" }
    init() {}
    func own() -> String { label + ", " + helper() + ", " + Shape.pick(0) }
}

class Square: Shape {
    func text() -> String { label + ", " + helper() }
    func later() -> () -> String { helper }
    static func picked() -> String { pick(1) }
}

class Again: Shape {
    var label = 7
    func helper() -> String { "again helper" }
    func text() -> String { "\(label) \(helper())" }
}

protocol Tagged {}
extension Tagged {
    private func helper() -> String { "tagged helper" }
    func viaProtocol() -> String { self.helper() }
}
struct Plain: Tagged { func text() -> String { helper() } }

func runMembers() {
    print(Square().text(), Square().later()(), Square.picked())
    print(Square().own())
    print(Again().text(), Again().own())
    print(Plain().text(), Plain().viaProtocol())
}
