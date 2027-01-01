import Foundation
let u = UUID(uuidString: "00112233-4455-6677-8899-AABBCCDDEEFF")!
func show(_ x: Any) { print(x); dump(x) }
let long = String(repeating: "long", count: 9)
var p = Pair(a: "x" + long, b: "y"); show(p); print(p.a, p.b)
let d = Dt(id: u, at: Date(timeIntervalSince1970: 5), end: nil); print(d.id, d.at.timeIntervalSince1970, d.end as Any); let ds = [d, d]; print(ds[1].id, MemoryLayout<Dt>.size)
let d2 = Dt(id: u, at: Date(timeIntervalSince1970: 5), end: Date(timeIntervalSince1970: 7)); print(d2.end!.timeIntervalSince1970); show(d2.id)
var e = D1(at: Date(timeIntervalSince1970: 1), n: 4); e.n += 1; e.at = Date(timeIntervalSince1970: 9); e.at.addTimeInterval(3); print(e.at.timeIntervalSince1970, e.n)
var o = Opt(answer: "a" + long, leave: nil, mins: 5); o.leave = "z" + long; o.mins = nil; show(o); o.leave?.append("q"); show([o, o])
let l = Lst(map: p, flags: ["a", long], items: [p, p]); show(l); print(l.flags, l.items.count, l.map.a)
show([RS.idle, .busy, .failed(p)]); show([RQ.a(x: 1, y: long), .b(true, 3), .c]); show([RL.s(long), .p(p), .l([1, 2]), .n])
show(Ctl(rel: .y, busy: true)); print(Ctl(rel: .z, busy: false).rel)
