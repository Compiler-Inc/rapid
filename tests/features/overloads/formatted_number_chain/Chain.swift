protocol FmtStyle {
    associatedtype FmtInput
    func render(_ value: FmtInput) -> String
}

struct IntNumStyle: FmtStyle {
    typealias FmtInput = Int
    var grouped: Bool = false
    func grouping(_ g: Bool) -> IntNumStyle { IntNumStyle(grouped: g) }
    func render(_ value: Int) -> String { grouped ? "int-g:\(value)" : "int:\(value)" }
}

struct DoubleNumStyle: FmtStyle {
    typealias FmtInput = Double
    var places: Int = 2
    func precision(_ p: Int) -> DoubleNumStyle { DoubleNumStyle(places: p) }
    func render(_ value: Double) -> String { "dbl-\(places):\(Int(value))" }
}

extension FmtStyle where Self == IntNumStyle {
    static var number: IntNumStyle { IntNumStyle() }
}

extension FmtStyle where Self == DoubleNumStyle {
    static var number: DoubleNumStyle { DoubleNumStyle() }
}

struct BoxInt {
    var v: Int
    func formatted<S: FmtStyle>(_ style: S) -> String where S.FmtInput == Int {
        style.render(v)
    }
}

struct BoxDouble {
    var v: Double
    func formatted<S: FmtStyle>(_ style: S) -> String where S.FmtInput == Double {
        style.render(v)
    }
}

protocol ParseStrat {
    associatedtype Out
    func parse(_ text: String) -> Out
}

struct StampStrat: ParseStrat {
    typealias Out = Int
    func parse(_ text: String) -> Int { text.count + 100 }
}

struct NameStrat: ParseStrat {
    typealias Out = String
    func parse(_ text: String) -> String { "s:\(text)" }
}

extension ParseStrat where Self == StampStrat {
    static var wire: StampStrat { StampStrat() }
}

extension ParseStrat where Self == NameStrat {
    static var nameWire: NameStrat { NameStrat() }
}

struct Stamp {
    let raw: Int
    init<S: ParseStrat>(_ text: String, strategy: S) where S.Out == Int {
        self.raw = strategy.parse(text)
    }
}

struct Label {
    let raw: String
    init<S: ParseStrat>(_ text: String, strategy: S) where S.Out == String {
        self.raw = strategy.parse(text)
    }
}

func runFormattedNumberChain() -> [String] {
    let a = BoxInt(v: 42).formatted(.number.grouping(true))
    let b = BoxDouble(v: 7.0).formatted(.number.precision(0))
    let c = Stamp("abc", strategy: .wire).raw
    let d = Label("abc", strategy: .nameWire).raw
    return [a, b, "\(c)", d]
}
