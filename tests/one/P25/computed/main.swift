func shown(_ value: Any) -> String { "\(value)".contains("Function") ? "a function" : "\(value)" }
func same<R, V>(_ name: String, _ ours: KeyPath<R, V>, _ stock: KeyPath<R, V>, _ root: R) {
  let both: Set<AnyKeyPath> = [ours, stock]
  print(name, type(of: ours), ours == stock, stock == ours, ours.hashValue == stock.hashValue, both.count, ours._kvcKeyPathString ?? "-", shown(root[keyPath: ours]))
}
var v = V([1, 2, 3])
same("total", total(), \V.total, v)
same("first", first(), \V.first, v)
same("shared", shared(), \V.shared, v)
same("limited", limited(), \V.limited, v)
same("watched", watched(), \V.watched, v)
same("action", action(), \V.action, v)
same("fixed", fixed(), \V.fixed, v) 
for i in 0..<3 { same("at", at(i), \V[at: i], v) }
print(at(1) == at(2), at(1) == at(1), at(1).hashValue == at(1).hashValue)
let long = "a string that needs memory of its own", pieces = ["x", long]
same("three", three(long, 2, pieces), \V[name: long, times: 2, more: pieces], v)
print(three("a", 1, []) == three("a", 2, []), three("a", 1, ["b"]) == three("a", 1, ["c"]), three("b", 1, []) == three("a", 1, []))
same("maybe", maybe(nil), \V[maybe: nil], v)
same("maybe", maybe(long), \V[maybe: long], v)
v[keyPath: first()] += 10
v[keyPath: at(2)] = 33
v[keyPath: maybe("x")] += 1
v[keyPath: watched()] = 6
v[keyPath: shared()] += 2
v[keyPath: action()] = { 77 }
print(v.raw, v.watched, store, v.action(), v[keyPath: action()](), v[keyPath: fixed()](4), log)

let node = Node(), leaf = Leaf()
node.next = leaf
node.last = leaf
same("node.v", nodeV(), \Node.v, node)
same("node.v of leaf", nodeV(), \Node.v, leaf)
same("leaf.v", leafV(), \Leaf.v, leaf)
same("title", title(), \Node.title, leaf)
same("count", count(), \Node.count, node)
same("node.watched", nodeWatched(), \Node.watched, node)
same("handler", handler(), \Node.handler, node)
same("act", act(), \Leaf.act, leaf)
same("key", key(long), \Node[key: long], leaf)
same("nextKeyed", nextKeyed(long), \Node.next?[key: long], node)
print(next() == \Node.next, last() == \Node.last, node[keyPath: next()] === leaf, node[keyPath: last()] === leaf)
print(leafV().hashValue == (\Leaf.v as AnyKeyPath).hashValue, key("a") == key("b"), handler() == \Node.handler)
node[keyPath: next()] = node
node[keyPath: last()] = nil
print(node.next === node, node.last == nil)
leaf[keyPath: nodeV()] = 5
leaf[keyPath: leafV()] += 1
leaf[keyPath: title()] = "four"
leaf[keyPath: key("ab")] += 1
leaf[keyPath: nodeWatched()] = 9
leaf[keyPath: act()] = { 5 }
leaf[keyPath: handler()] = { 6 }
print(leaf.v, leaf.watched, leaf.act(), leaf.handler(), leaf.plain, log)
let joined = (\Node.next?.title).appending(path: \.?.count)
print(node[keyPath: joined] as Any, node[keyPath: title().appending(path: \.count)])
