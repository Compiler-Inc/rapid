public struct Box {
    let make: () -> Int = { struct L { var a = 3; func t() -> Int { a * 2 } }; return L().t() }
    static let table: [String] = { enum E: String, CaseIterable { case a, b }; return E.allCases.map(\.rawValue) }()
    lazy var z: Int = { final class C { var k = 7 }; return C().k }()
}
public let global: Int = { struct G { static let v = 12 }; return G.v }()
