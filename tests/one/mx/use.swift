@freestanding(expression) macro str<T>(_ v: T) -> (T, String) = #externalMacro(module: "Demo", type: "Str")
@freestanding(expression) macro warn() -> Int = #externalMacro(module: "Demo", type: "Warn")
@freestanding(expression) macro uniq(_ v: Int) -> Int = #externalMacro(module: "Demo", type: "Uniq")
@freestanding(expression) macro loc() -> (String, Int, Int, String, String, Int) = #externalMacro(module: "Demo", type: "Loc")
@freestanding(declaration, names: arbitrary) macro fn(_ s: String) = #externalMacro(module: "Demo", type: "Fn")
@attached(member, names: named(made), named(init), named(Keys)) macro Mem() = #externalMacro(module: "Demo", type: "Mem")
@attached(peer, names: suffixed(Twice)) macro Peer() = #externalMacro(module: "Demo", type: "Peer")
@attached(accessor) macro Acc() = #externalMacro(module: "Demo", type: "Acc")
@attached(memberAttribute) macro Every() = #externalMacro(module: "Demo", type: "Every")
@attached(extension, conformances: Tagged, names: named(tag)) macro Ext() = #externalMacro(module: "Demo", type: "Ext")
@attached(body) macro Bod() = #externalMacro(module: "Demo", type: "Bod")
protocol Tagged { static var tag: String { get } }
@Mem @Ext struct A { var a: Int }
@Every struct St { var store: [String: Int] = [:]; var one: Int }
struct Host { @Peer func f() -> Int { 21 }; #fn("inner"); }
@Bod func body(_ i: Int) -> Int { i + 1 }
@Bod func none() -> Int
func run() {
  let k = 4
  print(#str(k + 1), #warn, #uniq(k), #str(#uniq(3)))
  print(#loc)
  print(A(z: 3).made, A.tag, A.Keys.k)
  var s = St(); s.one = 5; print(s.one, s.store)
  print(Host().fTwice(), Host.inner(), Host.Made.self)
  print(body(1), none())
}
run()
