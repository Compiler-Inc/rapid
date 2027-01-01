let doubleIt: (Int) -> Int = { $0 * 2 }
let strLen: (String) -> Int = { $0.count }

print("wrap:", wrapFn(doubleIt)?(7) ?? -1, wrapFn(strLen)?("hello") ?? -1)
print("nil:", (nilFn() as ((Int) -> Int)?) == nil, (nilFn() as ((String) -> Int)?) == nil)

if let pair = wrapTupleFn(9, strLen) {
    print("tuple:", pair.0, pair.1("abc"))
}

let someInner: ((Int) -> Int)?? = nestedWrap(doubleIt)
let nilInner: ((Int) -> Int)?? = nestedWrap(nil)
switch someInner {
case .some(.some(let fn)): print("nested-some:", fn(4))
case .some(.none): print("nested-some: inner-nil")
case .none: print("nested-some: outer-nil")
}
switch nilInner {
case .some(.some): print("nested-nil: value")
case .some(.none): print("nested-nil: inner-nil")
case .none: print("nested-nil: outer-nil")
}

let mappedSome = mapFn(doubleIt)
let mappedNil: ((Int) -> Int?)? = mapFn(nil)
print("map:", mappedSome?(5) ?? -1, mappedNil == nil)

var box = FnBox<String>()
print("box-init:", box.cb == nil, chainFn(box) == nil, callChain(box, "hi") ?? -1)
box.set(strLen)
print("box-set:", chainFn(box)?("swift") ?? -1, callChain(box, "swift") ?? -1)
let emptyBox: FnBox<String>? = nil
print("box-nil:", chainFn(emptyBox) == nil, callChain(emptyBox, "swift") ?? -1)
box.clear()
print("box-clear:", box.cb == nil)

let makeSome = closureReturningOpt(true, doubleIt)
let makeNil = closureReturningOpt(false, doubleIt)
print("closure:", makeSome()?(6) ?? -1, makeNil() == nil)

let mapper = TextMapper()
print("proto:", mapper.wrapMapper(strLen)?("world") ?? -1, mapper.nilMapper() == nil)

let erasedIntFn: Any = doubleIt
let castHit: ((Int) -> Int)? = castFn(erasedIntFn)
let castMiss: ((String) -> Int)? = castFn(erasedIntFn)
print("cast:", castHit?(11) ?? -1, castMiss == nil)

let erasedOptSome: Any? = doubleIt
let erasedOptNil: Any? = nil
let forceHit: ((Int) -> Int)? = forceCastOptFn(erasedOptSome)
let forceNil: ((Int) -> Int)? = forceCastOptFn(erasedOptNil)
print("force-cast:", forceHit?(12) ?? -1, forceNil == nil)

let checkedFn: (Int) throws(CalcError) -> Int = { n in
    if n < 0 { throw .negative }
    return n + 10
}
if let wrappedThrow = wrapThrowing(checkedFn) {
    let okVal = (try? wrappedThrow(5)) ?? -1
    var caught = false
    do {
        _ = try wrappedThrow(-1)
    } catch {
        caught = true
    }
    print("throws:", okVal, caught)
}

let sendableFn: @Sendable (Int) -> Int = { $0 + 100 }
print("sendable:", wrapSendable(sendableFn)?(3) ?? -1)
print("pass:", passWrapped(doubleIt)?(8) ?? -1)
print("local:", varLocalNil(true, doubleIt)?(9) ?? -1, varLocalNil(false, doubleIt) == nil)
