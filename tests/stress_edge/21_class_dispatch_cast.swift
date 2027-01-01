class Base {
    var val: Int
    init(_ val: Int) { self.val = val }
    func score() -> Int { return val }
}

class Mid: Base {
    override func score() -> Int { return super.score() * 2 + 1 }
}

final class Leaf: Mid {
    let extra: Int
    init(_ val: Int, _ extra: Int) {
        self.extra = extra
        super.init(val)
    }
    override func score() -> Int { return super.score() + extra }
}

final class Chain {
    var next: Chain?
    var val: Int
    init(_ val: Int, _ next: Chain? = nil) { self.val = val; self.next = next }
}

let items: [Base] = [Base(3), Mid(4), Leaf(5, 10)]
var tot = 0
var mids = 0
var leaves = 0
for obj in items {
    tot += obj.score()
    if obj is Mid { mids += 1 }
    if let lf = obj as? Leaf { leaves += lf.extra }
}
let forced = items[2] as! Leaf
print("disp:\(tot),\(mids),\(leaves),\(forced.score())")

let c3 = Chain(42)
let c2 = Chain(2, c3)
let c1 = Chain(1, c2)
let rFull: Chain? = c1
let rShort: Chain? = Chain(9, nil)
let rNil: Chain? = nil
print("chain:\(rFull?.next?.next?.val ?? -1),\(rShort?.next?.next?.val ?? -1),\(rNil?.next?.next?.val ?? -1)")
