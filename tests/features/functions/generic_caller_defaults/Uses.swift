import Foundation

func crossFileCalls() -> [String] {
    let base = #line
    let n1: NilTag = genNil()
    let n2: NilTag = genNilForward(1)
    let l1: Int = genLine()
    let f1: String = genFunc()
    let h = Holder(value: "box")
    let t1 = h.tag(9)
    let t2 = h.tag(9, [1, 2])
    let a1 = genAutoMagic("ok")
    let regex = try! GenRegex<String>(pattern: "xy*")
    return [
        "\(n1.value) \(n2.value)",
        "\(l1 - base) \(f1)",
        t1,
        t2,
        "\(a1) \(genDso("z"))",
        "\(regex.pattern) \(regex.options.rawValue)",
    ]
}
