func shown(_ value: Any) -> String { "\(value)".contains("Function") ? "a function" : "\(value)" }
func same<R, V>(_ name: String, _ ours: KeyPath<R, V>, _ stock: KeyPath<R, V>, _ root: R) {
  let both: Set<AnyKeyPath> = [ours, stock]
  print(name, type(of: ours), ours == stock, stock == ours, ours.hashValue == stock.hashValue, both.count, shown(root[keyPath: ours]))
}
func classes() {
let w = Wide(a: 2), s = WideSub(b: "sub"), l = WideLast()
for x in [w, s, l] {
  same("v1", v1(), \Wide.v1, x)
  same("c", c(), \Wide.c, x)
  same("at", at(3), \Wide[3], x)
  same("v2", v2(), \Wide.v2, x)
  same("o", o(), \Wide.o, x)
  same("observed", observed(), \Wide.observed, x)
  same("v3", v3(), \Wide.v3, x)
  same("plain", plain(), \Wide.plain, x)
  x[keyPath: v2()] = "written"
  x[keyPath: observed()] = 2
  x[keyPath: v3()] += 1
  x[keyPath: plain()] = 9
  x[keyPath: at(1)] += 1
  print(x.v1, x.v2, x.observed, x.v3, x.plain)
}
same("subV1", subV1(), \WideSub.v1, s)
same("subV2", subV2(), \WideSub.v2, l)
same("subExtra", subExtra(), \WideSub.extra, s)
same("subPlain", subPlain(), \WideSub.plain, s)
same("lastV2", lastV2(), \WideLast.v2, l)
same("lastV3", lastV3(), \WideLast.v3, l)
same("lastThird", lastThird(), \WideLast.third, l)
same("lastMore", lastMore(), \WideLast.more, l)
same("lastAct", lastAct(), \WideLast.act, l)
print(lastUp() == \WideLast.up, l[keyPath: lastUp()] == nil)
l[keyPath: lastUp()] = w
print(l[keyPath: lastUp()] === w)
bounded(s)
bounded(l)
}
func bounded<T: WideSub>(_ t: T) {
  same("below", below(T.self), \T.v2, t)
  same("belowPlain", belowPlain(T.self), \T.plain, t)
  t[keyPath: below(T.self)] = "below"
  t[keyPath: belowPlain(T.self)] += 1
  print(t.v2, t.plain)
}
func general<T, U: Hashable>(_ g: General<T, U>) {
  same("t", generalT(T.self, U.self), \General<T, U>.t, g)
  same("u", generalU(T.self, U.self), \General<T, U>.u, g)
  same("size", generalSize(T.self, U.self), \General<T, U>.size, g)
  same("id", generalId(T.self, U.self), \General<T, U>.id, g)
  g[keyPath: generalT(T.self, U.self)] = g.t
  g[keyPath: generalU(T.self, U.self)] = g.u
}
general(General("t", Int8(1)))
general(Special(5, "u"))
same("own", specialOwn(), \Special.own, Special(5, "u"))
func rest() {
let agent = Agent()
same("agentId", agentId(), \Agent.id, agent)
same("agentName", agentName(), \Agent.name, agent)
same("agentShown", agentShown(), \Agent.shown, agent)
}
func agents<T: Sendable>(_ t: T) {
  same("gagentT", gagentT(T.self), \GAgent<T>.t, GAgent(t))
  same("gagentId", gagentId(T.self), \GAgent<T>.id, GAgent(t))
}
agents("text")
agents(Int8(3))
same("stStored", stStored(), \St.Type.stored, St.self)
same("stMade", stMade(), \St.Type.made, St.self)
  same("metaShared", metaShared(), \WideSub.Type.shared, WideSub.self)
St.self[keyPath: stStored()] += 4
St.self[keyPath: stMade()] = "five5"
print(St.stored)
classes()
rest()
