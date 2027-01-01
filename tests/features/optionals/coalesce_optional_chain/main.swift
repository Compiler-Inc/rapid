let h = Holder()
let first = h.activeTag() ?? -1
h.current = Box(3)
let second = h.activeTag() ?? -1
print(first, second, h.chainTag(a: nil, b: Box(4), c: Box(5)) ?? -1, h.bothNonOpt(a: Box(7), b: Box(8)) ?? -1)
