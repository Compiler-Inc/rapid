func same<R, V>(_ name: String, _ ours: KeyPath<R, V>, _ stock: KeyPath<R, V>, _ root: R) {
  let both: Set<AnyKeyPath> = [ours, stock]
  print(name, type(of: ours), ours == stock, stock == ours, ours.hashValue == stock.hashValue, both.count, root[keyPath: ours])
}
let long = "a string that needs memory of its own"
func all() {
  var v = V([1, 2])
  same("empty", empty(Empty()), \V[Empty()], v)
  let b = B1024(3), other = B1024(4)
  same("big", big(b, long), \V[big: b, Empty(), long], v)
  print(big(b, long) == big(other, long), big(b, "a") == big(b, "b"), big(b, "a") == big(b, "a"))
  same("anyInt", anyInt(5), \V[any: 5], v)
  same("anyText", anyText(long), \V[any: long], v)
  same("anyRef", anyRef(Ref(5)), \V[any: Ref(5)], v)
  same("anyMaybe", anyMaybe(Ref(5)), \V[any: Ref(5) as Ref?], v)
  same("anyMaybe nil", anyMaybe(nil), \V[any: nil as Ref?], v)
  print(anyMaybe(nil) == anyMaybe(Ref(1)), anyInt(1) == anyInt(2), anyInt(1) == anyText("1"), anyRef(Ref(1)) == anyRef(Ref(1)))
  same("two", two(long, 3), \V[two: long, Int8(3)], v)
  same("owt", owt(3, long), \V[two: Int8(3), long], v)
  print(two("a", 1) == two("a", 2), owt(1, "a") == owt(1, "b"))
  let odd = Odd(4), r = Ref(9)
  for c in [Choice.none, .some(r), .text(long)] {
    same("mixed", mixed(1, odd, true, r, c), \V[1, odd, true, r, c], v)
    print(mixed(1, odd, true, r, c) == mixed(1, odd, false, r, c), mixed(1, odd, true, r, c) == mixed(1, odd, true, r, .some(Ref(8))))
  }
  same("floats", floats(1.5, 2.25), \V[1.5, 2.25], v)
  same("object", object(r), \V[any: r], v)
  v[keyPath: empty(Empty())] = 50
  v[keyPath: big(b, long)] += 1
  print(v)
  v[keyPath: two("k", 2)] = "two"
  print(v)
  v[keyPath: owt(6, long)] = 7
  print(v)
  v[keyPath: anyText("k")] += "!"
  v[keyPath: mixed(1, odd, true, r, .some(r))] = 77
  print(v)
  func grids<T>(_ t: T) {
    var g = Grid(t: Grid(t: t))
    same("grid", grid(T.self, r, long), \Grid<T>[r, long], g.t)
    same("gridKey", gridKey(T.self, long), \Grid<T>[long], g.t)
    same("gridTwice", gridTwice(T.self, r, long), \Grid<Grid<T>>[r, long][r, "inner"], g)
    same("gridObject", gridObject(T.self, r), \Grid<T>[r], g.t)
    print(gridTwice(T.self, r, "a") == gridTwice(T.self, r, "b"), grid(T.self, r, "a") == grid(T.self, Ref(1), "a"))
    g[keyPath: gridTwice(T.self, r, long)] = t
    let joined = (\Grid<Grid<T>>.t).appending(path: grid(T.self, r, long))
    g[keyPath: joined] = t
    print(g, joined == (\Grid<Grid<T>>.t).appending(path: \Grid<T>[r, long]))
  }
  grids(long)
  grids(Int8(2))
  grids(r)
}
for _ in 0..<3 { all() }
print("live", Ref.live)
