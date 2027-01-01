func shown(_ value: Any) -> String { "\(value)".contains("Function") ? "a function" : "\(value)" }
func same<R, V>(_ name: String, _ ours: KeyPath<R, V>, _ stock: KeyPath<R, V>, _ root: R) {
  let both: Set<AnyKeyPath> = [ours, stock]
  print(name, type(of: ours), ours == stock, stock == ours, ours.hashValue == stock.hashValue, both.count, shown(root[keyPath: ours]))
}
let long = "a string that needs memory of its own"
func counts<T: P & Q>(_ t: T) {
  same("count1", count1(T.self), \Box<T>.count, Box(t: t))
  same("count2", count2(T.self), \Box<T>.count, Box(t: t))
  same("count3", count3(T.self), \Box<T>.count, Box(t: t))
  same("count4", count4(T.self), \Box<T>.count, Box(t: t))
  same("count5", count5(String.self, T.self), \Box<T>.count, Box(t: t))
  print(count1(T.self) == count4(T.self))
}
counts(One(3))
same("count1 Int8", count1(Int8.self), \Box<Int8>.count, Box(t: 1))
same("count6", count6(), \Box<Int>.count, Box(t: 1))
same("inner", inner(One.self), \Box<One>.inner, Box(t: One(8)))
func nested<A, B: P>(_ a: A, _ b: B) {
  var i = Outer<A>.Inner(a: a, b: b, n: 5)
  same("a", innerA(A.self, B.self), \Outer<A>.Inner<B>.a, i)
  same("n", innerN(A.self, B.self), \Outer<A>.Inner<B>.n, i)
  same("both", innerBoth(A.self, B.self), \Outer<A>.Inner<B>.both, i)
  same("key", innerKey(A.self, B.self, long), \Outer<A>.Inner<B>[long], i)
  print(innerKey(A.self, B.self, "a") == innerKey(A.self, B.self, "b"))
  i[keyPath: innerKey(A.self, B.self, long)] = a
  i[keyPath: innerN(A.self, B.self)] += 1
  print(i)
  var o = Outer(inner: .init(a: a, b: One(1), n: 2))
  same("through", through(A.self), \Outer<A>.inner.b.p, o)
  o[keyPath: through(A.self)] = 44
  print(o)
}
nested(long, One(2))
nested(Int8(1), One(2))
nested((1, long), One(2))
func many<A: P, B: P, C: P, D: P, E, F>(_ m: Many<A, B, C, D, E, F>) {
  typealias M = Many<A, B, C, D, E, F>
  var m = m
  same("many.f", manyF(M.self), \M.f, m)
  same("many.all", manyAll(M.self), \M.all, m)
  same("many.key", manyKey(M.self, long), \M[long], m)
  m[keyPath: manyAll(M.self)] = "four"
  m[keyPath: manyKey(M.self, "ab")] = m.f
  m[keyPath: manyF(M.self)] = m.f
  print(m)
}
many(Many<One, One, One, One, Int8, String>(a: One(1), f: long, n: 3))
many(Many<One, One, One, One, String, Int8>(a: One(1), f: 2, n: 3))
func requirements<T: R>(_ t: T) {
  var t = t
  same("p", inheritedP(T.self), \T.p, t)
  same("first", firstItem(T.self), \T.first, t)
  print((\T.last.hashValue) == lastHash(T.self), t[keyPath: lastHash(T.self)] == t.last.hashValue)
  t[keyPath: inheritedP(T.self)] += 2
  print(t)
  t[keyPath: firstItem(T.self)] = t.last
  print(t)
}
requirements(One(6))
var fun = Fun<Int>(f: { $0 + 1 }, n: 2), text = Fun<String>(f: { $0 + "!" }, n: 3)
same("funInt", funInt(), \Fun<Int>.f, fun)
same("funT", funT(String.self), \Fun<String>.f, text)
func funs<T>(_ f: Fun<T>) { same("generic funT", funT(T.self), \Fun<T>.f, f); same("funN", funN(T.self), \Fun<T>.n, f) }
funs(text)
fun[keyPath: funInt()] = { $0 * 3 }
text[keyPath: funT(String.self)] = { $0 + "?" }
print(fun.f(5), text.f("a"), fun[keyPath: funInt()](6), text[keyPath: funT(String.self)]("b"))
func tuples<T>(_ t: T, _ u: T) {
  var all = (t, 5, last: u)
  same("tuple", tuple(T.self), \(T, Int, last: T).last, all)
  all[keyPath: tuple(T.self)] = t
  print(all)
}
tuples("a", long)
tuples(Int8(1), 2)
var held = Box<() -> Int>(t: { 1 })
same("boxedFun", boxedFun(), \Box<() -> Int>.t, held)
held[keyPath: boxedFun()] = { 9 }
print(held.t(), held[keyPath: boxedFun()]())
