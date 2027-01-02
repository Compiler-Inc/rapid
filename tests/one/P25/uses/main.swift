func fresh() -> S {
  let i = In(x: 1, r: Ref(1), name: "a string that needs memory of its own")
  return S(i: i, j: In(x: 2, r: Ref(2), name: "j"), o: i, list: [i], ref: Ref(3))
}
func show(_ s: S) { print(s.i.x, s.i.r.n, s.i.name, s.j.x, s.j.name, s.o?.x as Any, s.ref.n, log); log = [] }
func all() {
  var s = fresh(), t = fresh()
  order(&s, \.i.x); show(s)
  order(&s, \.o!.x); show(s)
  orderObject(s.ref, \.n); show(s)
  orderObject(s.ref, \.self.n); show(s)
  print(readFirst(&s, \.i.x)); show(s)
  print(readLast(s, &t, \.i.x)); show(t)
  part(&s, \.j); show(s)
  part(&s, \.list[0]); print(s.list[0].x)
  partOfPart(&s, \.i, \.name); show(s)
  partOfPart(&s, \.o!, \.name); print(s.o!.name)
  inside(&s, \.x); inside(&s, \.r.n); show(s); print(s.j.r.n)
  for fail in [false, true] {
    do { try throwing(&s, \.i.x, fail); print("fine") } catch { print(error) }
    do { try throwing(&s, \.list[0].x, fail); print("fine") } catch { print(error) }
    do { try throwingObject(s.ref, \.n, fail); print("fine") } catch { print(error) }
    show(s); print(s.list[0].x)
  }
  both(&s, &t, \.i.x, \.j.name); show(s); show(t)
  let r = take(s, \.i.r); print(r === s.i.r)
  ignored(s, \.ref)
  give(&s, \.i.r, Ref(50)); give(&s, \.ref, r); show(s)
  giveAny(r, \.next, Ref(60)); giveAny(r, \.n, 61); giveAny(r, \.next!.n, 62); print(r.next!.n, r.n)
  modifyAny(&s, \.i.x); modifyAny(&s, \.ref.n); show(s)
  print(sent(s, \.i.x), lens(Lens(s)).v)
  let p = Proxy(s), q = Proxy(s.i)
  proxySet(p, s.j); proxyBump(q); show(p.v); print(q.v.x)
}
for _ in 0..<3 { all() }
print("live", Ref.live)
