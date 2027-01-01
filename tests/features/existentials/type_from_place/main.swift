import Foundation
print(dict("a", nil).count, dict(nil, 2)["n"]!, dict(nil, nil)["unit"]!)
print(one("a"), one(nil), assign("b"), assign(nil), arr(nil), arr("c"))
print(q(P(x: 1)), q(nil))
let d = Date(timeIntervalSince1970: 5)
print(nest(nil, d, c: d) == d, nest(d, nil, c: Date(timeIntervalSince1970: 0)) == nil)
print(row(nil, d, past: false).est == d, row(d, nil, past: true).est == nil)
let b = Box(), cs = [C(v: 1), C(v: 2)]
fill(b, cs); print(b.colors!, b.values!, b.plain)
fillPath(b, cs); print(b.colors!, type(of: b.colors![0]))
print(over([1: Drawn(overlay: Sub(4))]), over2([Drawn(overlay: Sub(5))]), ret(cs), opt(cs), opt2(cs)!)
