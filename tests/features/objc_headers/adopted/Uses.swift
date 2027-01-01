import Foundation

/// What Box takes over from its protocols can be overridden, and its init is one that a subclass needs.
class Loud: Box {
    var calls = 0
    override var count: Int {
        get { super.count }
        set { calls += 1; super.count = newValue }
    }
    override func add(_ n: Int) { super.add(n * 2) }
    override func extra(for n: Int) -> String { super.extra(for: n) + "!" }
    override class func limit() -> Int { super.limit() + 1 }
    required init(title: String) { super.init(title: title.uppercased()) }
}

func made<T: Box>(_ type: T.Type, _ title: String) -> T { type.init(title: title) }

func run() {
    let b = Box(title: "b")
    b.add(4)
    print(b.title, b.count, b.twice(), Box.limit(), b.extra(for: 3))
    let l = made(Loud.self, "loud")
    print(l.title, l.twice(), l.calls, type(of: l).limit(), l.extra(for: 1))
    let any: any Counted = l
    any.count = 7
    any.add(1)
    print(any.count, l.calls)
    print(totalOf([b, l]))
    let p = Plain()
    p.seen = 5
    print((p.copy() as! Plain).seen, (p.copy(with: nil) as! Plain).seen)
    let two = Pair<Box, NSArray>(first: b, rest: [l])
    print(two.first.title, two.rest.count)
}
