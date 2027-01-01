print(givePair(3), giveOne(4), giveNone())
do {
    let (a, b, c) = giveClass(5)
    print(a.n, b, c.n, Counted.alive)
}
print("alive", Counted.alive)
print(forward(1, "x", 2.5), forward(Counted(9)).n, forward(), forwardMixed(), forwardMixed(true, [1]))
print("alive", Counted.alive)
print(sums(3, 4), goSome(), Counted.alive)
print(grow(1), grow(2, "a", [3]), ofTuple(()), ofTuple((1, "b")))
print(someNames(), equals(1), equals(2))
print(calls(), picks(), zips(6))
print(wholes(nil), wholes("s"), applies(8), boxes(9))
print(allEquals(1), allEquals(2), many(6).0, many(6).2.n)
do {
    let all = callAll(got(7))
    print(all[0], all[1], (all[2] as! Counted).n, all[3], Counted.alive)
    let some = later(8)
    print((some[0]() as! Counted).n, some[1](), (some[0]() as! Counted).n, Counted.alive)
}
print("alive", Counted.alive)
print(nested(1), callAll(keptBoth(3)), totals(), sizes(12, "ab"))
do {
    let k = kept(4), none = keptNone()
    print(k()[0], (k()[1] as! Counted).n, k()[2], k()[1] as AnyObject === k()[1] as AnyObject, none().count, Counted.alive)
    let m = maps(9)
    print(m.0, m.1.0.n, m.1.1, Counted.alive)
}
print("alive", Counted.alive)
