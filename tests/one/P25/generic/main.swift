func same<R, V>(_ name: String, _ ours: KeyPath<R, V>, _ stock: KeyPath<R, V>, _ root: R) {
  let both: Set<AnyKeyPath> = [ours, stock]
  print(name, type(of: ours), ours == stock, stock == ours, ours.hashValue == stock.hashValue, both.count, ours._kvcKeyPathString ?? "-", root[keyPath: ours])
}
struct Big { var a = "a"; var b = 1.5; var c = [1, 2] }
func boxes<T>(_ t: T) {
  var box = Box(first: 1, t: t, last: 9)
  same("first", boxFirst(T.self), \Box<T>.first, box)
  same("t", boxT(T.self), \Box<T>.t, box)
  same("last", boxLast(T.self), \Box<T>.last, box)
  same("count", boxCount(T.self), \Box<T>.count, box)
  same("at", boxAt(T.self, 5), \Box<T>[at: 5], box)
  print(boxAt(T.self, 5) == boxAt(T.self, 6))
  box[keyPath: boxAt(T.self, 70)] = t
  box[keyPath: boxLast(T.self)] += 1
  print(box)
  let g = GBox(t), s = Sub(q: t)
  same("gbox.t", gboxT(T.self), \GBox<T>.t, g)
  same("gbox.n", gboxN(T.self), \GBox<T>.n, g)
  same("gbox.open", gboxOpen(T.self), \GBox<T>.open, g)
  same("sub.q", subQ(T.self), \Sub<T>.q, s)
  g[keyPath: gboxOpen(T.self)] += 1
  g[keyPath: gboxN(T.self)] = 8
  g[keyPath: gboxT(T.self)] = t
  s[keyPath: subQ(T.self)] = t
  print(g.open, g.n, g.t, s.q, s[keyPath: gboxN([T].self)])
  same("array.count", arrayCount(T.self), \[T].count, [t, t])
  same("array.at", arrayAt(T.self, 1), \[T][1], [t, t])
  var list = [t, t, t]
  list[keyPath: arrayAt(T.self, 2)] = t
  print(list, arrayAt(T.self, 1) == arrayAt(T.self, 2))
}
boxes("a string that needs memory of its own")
boxes(Int8(7))
boxes(Big())
func shapes<T: Shape>(_ t: T) {
  var t = t
  same("sides", shapeSides(T.self), \T.sides, t)
  same("name", shapeName(T.self), \T.name, t)
  t[keyPath: shapeName(T.self)] += "!"
  print(t)
}
shapes(Square(name: "square"))
same("dict", dictCount(String.self, Int.self), \[String: Int].count, ["a": 1])
same("lower", lower(Double.self), \Range<Double>.lowerBound, 1.5..<2)
same("string", stringCount(), \String.count, "abc")
var lens = Lens(value: Point(x: 1, y: 2))
setLensY(&lens, 20)
print(lensX(lens), lens.value)
