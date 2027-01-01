var sum = 0
let b = Box<Int>({ sum += $0 }, { 4 })
b.cb(b.make())
let inner = Outer<Int>.Inner { sum += $0 }
inner.cb(2)
let po = PrivOpen<String>("ok")
let pf = PrivFixed<Int> { sum += $0 }
pf.send(6)
let sf = SubFixed<String>()
let so = SubOpen<Int>(9)
let item = RefItem(42)
let wh = WeakHolder(item)
let og = ObjGeneric<Int>(8)
let of = ObjFixed<Int> { sum += $0 }
of.cb(10)
print(sum, b.x, inner.x, po.read(), po.x, pf.x, sf.u, sf.y, so.u, so.y, wh.item?.tag ?? -1, wh.x, og.x, og.t, of.x)
