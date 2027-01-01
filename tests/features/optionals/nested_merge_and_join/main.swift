let dt = DeepTuple(payload: ((3, 4), 5))
print("deepTuple:", castDeepTuple((10, dt)), castDeepTuple("nope"))

let toSome = TripleOpt(depth: .some(.some(.some(77))))
let toInnerNil = TripleOpt(depth: .some(.none))
let toOptSome: TripleOpt? = toSome
let toOptNil: TripleOpt? = nil
print("tripleOpt:", castTripleOpt(toOptSome as Any), castTripleOpt(toOptNil as Any), castTripleOpt(toInnerNil as Any))

let dw = Wrap(inner: Wrap(inner: DeepWrap(nested: Wrap(inner: Wrap(inner: Wrap(inner: 99))))))
print("deepWrap:", castDeepWrap(dw), castDeepWrap(0))
ignoredDeepCast((1, dt))

let box1: any DescribableBox = IntDescribable(current: 42)
let box2: any DescribableBox = IntDescribable(current: nil)
print("opened:", readOpenedProp(box1), readOpenedProp(box2), readOpenedCall(box1), readOpenedCall(box2), chainOpened(box1), chainOpened(box2))

let dbl: (Int) -> Int = { $0 * 2 }
let add5: (Int) -> Int = { $0 + 5 }
let holder = FnHolder<Int>(fn: dbl)
print("ternary:", joinTernary(holder, true)?(6) ?? -1, joinTernary(holder, false) == nil)
print("ifExpr:", joinIfExpr(dbl as Any, true)?(8) ?? -1, (joinIfExpr(dbl as Any, false) as ((Int) -> Int)?) == nil, (joinIfExpr("x" as Any, true) as ((Int) -> Int)?) == nil)
print("switchExpr:", joinSwitchExpr(.first, dbl, add5)?(4) ?? -1, joinSwitchExpr(.second, dbl, add5)?(4) ?? -1)
let arr = arrayOfOptFn(holder)
print("array:", arr.count, arr[0]?(9) ?? -1, arr[1] == nil)
