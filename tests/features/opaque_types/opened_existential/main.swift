let small: any P = SmallItem(n: 4)
let big: any P = BigItem(a: 10, b: 20, c: 30, d: 40, s: "huge")
let both: any BaseP & P2 = SmallItem(n: 5)

print("small:", eraseSmall(small).describe())
print("inh:", eraseInherited(big).describe())
print("base:", eraseToBaseProto(big).rval())
do {
    let q1 = eraseBig(small, extra: "one")
    let q2 = q1
    print("copy:", q1.describe(), q2.describe())
}
print("alive1:", RefBox.alive)
do {
    let q1 = eraseBig(big, extra: "two")
    var q2 = eraseBig(small, extra: "tmp")
    q2 = q1
    print("assign:", q2.describe())
}
print("alive2:", RefBox.alive)
print("class:", eraseClass(small).cname(), eraseClass(big).cname())
print("optClass:", eraseOptClass(small, true)?.cname() ?? "nil", eraseOptClass(small, false)?.cname() ?? "nil")
print("opt:", eraseOpt(small, true)?.describe() ?? "nil", eraseOpt(small, false)?.describe() ?? "nil")
let (pq, pi) = erasePair(big)
print("pair:", pq.describe(), pi)
print("arr:", eraseArr(small).map { $0.describe() })
print("prop:", eraseProp(both).describe())
print("sub:", eraseSub(both, 99).describe())
print("chain:", eraseChain(small).tag())
print("static:", eraseStatic(SmallItem.self, 77).describe())
print("throwsOk:", (try? eraseThrowing(small, false))?.describe() ?? "err")
print("throwsErr:", (try? eraseThrowing(small, true))?.describe() ?? "err")
print("forward:", eraseAndForward(small), eraseAndForward(big))
print("alive3:", RefBox.alive)
