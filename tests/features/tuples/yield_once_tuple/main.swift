let h = Holder(stored: (tag: 1, flags: 2, code: 30, payload: 40, extra: 50), item: "ok")
let r = h.record
print(r.tag, r.flags, r.code, r.payload, r.extra, h.item)

let q = QuadBox(stored: (a: 3, b: 4, c: 50, d: 60))
let qv = q.value
print(qv.a, qv.b, qv.c, qv.d)

let t = TripleBox(stored: (7, 8, 9))
let tv = t.value
print(tv.0, tv.1, tv.2)

let p = PairBox(pair: (key: 11, value: "eleven"))
let pv = p.entry
print(pv.key, pv.value)
