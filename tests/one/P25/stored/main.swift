var s = S(a: 1, i: 2, k: 3, o: Inner(b: 4, name: "o"), n: Inner(b: 5, name: "n"), t: (6, "t"))
func same<R, V>(_ name: String, _ ours: KeyPath<R, V>, _ stock: KeyPath<R, V>, _ root: R) {
  let both: Set<AnyKeyPath> = [ours, stock]
  print(name, type(of: ours), ours == stock, stock == ours, ours.hashValue == stock.hashValue, both.count, ours._kvcKeyPathString ?? "-", root[keyPath: ours])
}
same("a", sA(), \S.a, s)
same("k", sK(), \S.k, s)
same("name", sName(), \S.n.name, s)
same("chain", sChain(), \S.o?.b, s)
same("force", sForce(), \S.o!.b, s)
same("tuple", sTuple(), \S.t.1, s)
same("self", sSelf(), \S.self, s)
let base = Base(s), derived = Derived(s), box = Box(first: 1, t: "box", last: 9), gbox = GBox("gbox")
same("w", baseW(), \Base.w, base)
same("w of derived", baseW(), \Base.w, derived)
same("z", baseZ(), \Base.z, base)
same("s.i", baseSI(), \Base.s.i, base)
same("extra", extra(), \Derived.extra, derived)
same("box.t", boxT(), \Box<String>.t, box)
same("box.last", boxLast(), \Box<String>.last, box)
same("gbox.t", gboxT(), \GBox<String>.t, gbox)
same("gbox.n", gboxN(), \GBox<String>.n, gbox)
same("appended", sName().appending(path: \String.count), \S.n.name.count, s)
print(sA() === sA(), sA() == sK(), sName() == sTuple())

print(read(s, \S.n.name), read(s, sTuple()), readInt(base, \Base.w), readInt(base, baseSI()))
write(&s, \S.t.1, "written")
write(&s, sName(), "also written")
s[keyPath: sA()] = 11
s[keyPath: sForce()] += 1
s[keyPath: sSelf()].i = 12
print(s)
writeInt(base, \Base.s.i, 13)
base[keyPath: baseW()] += 1
base[keyPath: baseSI()] += 1
print(base.w, base.s.i)
change(&s, \S.i)
change(&s, sForce())
changeObject(base, baseW())
changeObject(derived, \Base.s.i)
print(s.i, s.o as Any, base.w, derived.s.i)
gbox[keyPath: gboxT()] += "!"
gbox[keyPath: gboxN()] = 30
print(gbox.t, gbox.n, readAny(gbox, gboxT()), readAny(s, sTuple()), readAny(box, \Box<String>.last))
writeAny(&s, sTuple(), "any")
var copy = box
writeAny(&copy, boxLast(), 90)
print(s.t.1, copy, box.last)
