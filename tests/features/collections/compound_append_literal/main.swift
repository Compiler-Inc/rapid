let p1 = appendPairs("k", 2)
print("p1", p1.count, p1[0].0, p1[0].1, p1[1].0, p1[1].1)
let p2 = appendContents("m", 5)
print("p2", p2.count, p2[0].0, p2[0].1, p2[1].0, p2[1].1)
let p3 = appendExistential([
    Opt(name: "verbose", short: "v", tag: IntTag(1)),
    Opt(name: "quiet", short: nil, tag: IntTag(2))
])
print("p3", p3.count, p3.map { $0.0 })
let p4 = appendTernary(false, "a", "b", 9)
print("p4", p4.count, p4[0].0, p4[1].0, p4[1].1)
