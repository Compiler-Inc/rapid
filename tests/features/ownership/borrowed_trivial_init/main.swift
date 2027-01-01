let a = wrapInt(7)
let b = wrapOpt(9)
let c = wrapEnum(.code(3))
let h = TrivHandle(raw: nil, tag: 4)
let d = wrapHandle(h)
let e = wrapHandleDeleg(h)
let m = wrapMixed("hi", 5)
let x = wrapExt(6)
let s = wrapSelf(h)
print(a.n, b.value ?? -1, m.count, x.count, d.handle.tag, e.handle.tag, s.handle.tag)
switch c.item {
case .none: print("none")
case .code(let v): print("code \(v)")
}
