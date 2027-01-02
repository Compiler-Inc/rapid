// Dynamic Self overrides, inherited Self getter, optional chaining Self, weak/unowned.
class Base {
    var tag: String
    required init(_ tag: String) { self.tag = tag }
    var me: Self { self }
    var maybeMe: Self? { tag.isEmpty ? nil : self }
    func clone() -> Self { Self(tag + "+") }
    func label() -> String { "B:\(tag)" }
}

class Sub: Base {
    var extra: Int = 7
    override func label() -> String { "S:\(tag):\(extra)" }
    override func clone() -> Self {
        let s = super.clone()
        s.extra = extra + 1
        return s
    }
}

final class WeakHolder {
    weak var target: Sub?
    init(_ t: Sub?) { self.target = t }
}

func testWeakChain() {
    var s: Sub? = Sub("x")
    let h = WeakHolder(s)
    print("before=\(h.target?.me.label() ?? "nil")")
    h.target?.extra = 42
    print("mut=\(h.target?.extra ?? -1)")
    s = nil
    print("after=\(h.target?.me.label() ?? "nil")")
}

let b: Base = Sub("hi")
print(b.me.label(), b.maybeMe?.label() ?? "nil", b.clone().label())
let empty: Base = Sub("")
print(empty.maybeMe?.label() ?? "nil")
testWeakChain()

class Owner {
    var name: String
    var child: Child?
    init(_ name: String) { self.name = name }
}
class Child {
    unowned let owner: Owner
    init(_ owner: Owner) { self.owner = owner }
    func who() -> String { owner.name }
}
let ow = Owner("boss")
let ch = Child(ow)
ow.child = ch
print("unowned=\(ch.who())")
