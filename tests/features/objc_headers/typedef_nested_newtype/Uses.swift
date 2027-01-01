import Foundation

extension GreetableRef {
    func loud() -> String { greet().uppercased() }
}

final class Greeter: NSObject, Greetable {
    func greet() -> String { "hi" }
}

extension TagKey {
    var upper: String { rawValue.uppercased() }
}

func run() {
    let g: GreetableRef = Greeter()
    print(g.loud())
    let t: TagKey = .alpha
    let e1: ExtTag = .beta
    let e2 = ExtTag("custom")
    print(t.upper, e1.rawValue, e2.rawValue)
    let p = Container.Point(x: 3, y: 4)
    let m: Container.Mode = .on
    print(p.x, p.y, m.rawValue)
    let packed = PackedBits()
    let simple = SimpleBits()
    print(BitUser().readPacked(packed, simple: simple))
}
