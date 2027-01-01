var names = Names()
print(fill(&names, "a"), fill(&names, "b"), names.items)
let box = Box(4).map { n in let s = "n\(n)"; return s }
print(box.value, Pair(1, "z").both)
print(sizes(1, UInt8(2)), picked())
print(await later("q", 1), await later(7, 5))
let c = Counter()
print(await c.add(2), await c.add(3))
