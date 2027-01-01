// The programs of loops.tt, switch.tt, errors.tt and casts.tt in source, for the stock compiler on macOS:
//   clang -c fork.c && swiftc -swift-version 5 -Onone -module-name M h.swift main.swift fork.o -o stock && ./stock | diff -b - ../paths.txt
// Only functions that are not here may differ: they use what source cannot say, or end in a trap.
func ifElse() { if yes() { a() } else if no() { b() } else { c() }; d() }
func ifLet() { if let o = makeMaybe() { a(); use(o) } else { b() }; c() }
func ifSeveral() { if yes(), let o = makeMaybe(), check(o), var p = makeMaybe() { use(o); use(p); if false { p = o } } else { b() } }
func ifCase() {
    if case .two(_, let o) = makeShape() { a(); use(o) } else { b() }
    if case .num(let n) = makeShape() { useInt(n) }
    if case .two = makeShape() { c() }
    if case .two(let both) = makeShape() { d(); if false { print(both) } }
}
func guardLet() -> Obj { guard let o = makeMaybe(), check(o) else { b(); return make() }; a(); return o }
func guardCase() { guard case (.one(let x), .one(let y)) = makePair() else { b(); return }; use(x); use(y) }
func countDown() { while yes() { a(); if no() { continue }; b(); if no() { break }; c() }; d() }
func whileLet() { while let o = makeMaybe() { use(o); if no() { break }; a() }; b() }
func repeatUntil() { repeat { a(); if no() { continue }; if no() { break }; b() } while yes(); c() }
func labelled() {
    outer: while yes() {
        let o = make()
        while yes() { let p = make(); if no() { continue outer }; if no() { break outer }; use(p) }
        use(o)
    }
    d()
}
struct List: Sequence { func makeIterator() -> Walk { Walk(items: makeItems()) } }
struct Walk: IteratorProtocol { var items: Items; mutating func next() -> Obj? { items.next() } }
func forIn() { for o in List() { use(o); if no() { continue }; if no() { break }; a() }; b() }
func forCaseWhere() { for o in List() where check(o) { use(o) } }
func deferred() { defer { a() }; defer { b(); if yes() { c() } }; if no() { return }; d() }
func deferredInLoop() { while yes() { let o = make(); defer { use(o) }; if no() { continue }; if no() { break }; a() }; d() }
func deferredReturn() -> Obj { let o = make(); defer { a() }; return o }
func after<T>(_ first: () -> Void, _ value: @autoclosure () -> T) -> T { first(); return value() }
func pick() -> Obj { yes() ? make() : no() ? make() : make() }
func pickNumber() -> Int { yes() ? makeInt() : makeInt() }
func value() { let o = if let m = makeMaybe() { after(a, m) } else { after(b, make()) }; use(o) }
func valueOfSwitch() -> Int { switch makePlain() { case .red: makeInt(); case .green: after(a, makeInt()); case .blue: stop() } }
func nestedValue() -> Obj { if yes() { if no() { make() } else { after(a, make()) } } else { make() } }

func plain() { switch makePlain() { case .red: a(); case .blue: b(); default: c() }; d() }
func bools() { switch yes() { case true: a(); case false: b() } }
func shapes() { switch makeShape() { case .empty: a(); case .one(let o): use(o); case .two: b(); case .num(let n): useInt(n) }; d() }
func bindings() {
    switch makeShape() { case .two(let o, _): a(); use(o); case .one(var o): b(); use(o); if false { o = make() }; default: c() }
    d()
}
func wheres() {
    switch makeShape() {
    case .one(let o) where check(o): a(); use(o)
    case .one(let o) where yes(): b(); use(o)
    case _ where no(): c()
    case .one: d()
    default: a(); b()
    }
}
func several() { switch makeShape() { case .empty, .num(_): a(); case .one(let o), .two(_, let o): use(o) }; d() }
func severalWhere() {
    switch makeShape() { case .one(let o) where check(o), .two(let o, _) where yes(), .two(_, let o): use(o); default: a() }
    d()
}
func whole() { switch makeShape() { case .empty: a(); case let s: b(); if case .one(let o) = s { use(o) } } }
func wholeVar() { switch make() { case var o where check(o): use(o); if false { o = make() }; case _: a() } }
func pairs() {
    switch makePair() {
    case (.one(let x), .one(let y)): use(x); use(y)
    case (.one(let x), _): a(); use(x)
    case (_, .two(let y, let z)): b(); use(y); use(z)
    case (let s, .empty): c(); if false { print(s) }
    default: d()
    }
}
func trees() {
    switch makeTree() {
    case .leaf: a()
    case .node(.leaf, let o, .leaf): use(o)
    case .node(.node(_, let p, _), let o, let right): use(p); use(o); if false { print(right) }
    case .node(let left, _, _): b(); if false { print(left) }
    }
    d()
}
func falling() { switch makePlain() { case .red: a(); fallthrough; case .green: b(); if yes() { fallthrough }; c(); default: d() } }
func fallingValues() { switch makeShape() { case .one(let o): a(); fallthrough; case .two(let o, _): use(o); default: b() } }
func breaking() {
    loop: while yes() {
        switch makeShape() {
        case .one(let o): if check(o) { break }; a()
        case .two: break loop
        case .num: continue loop
        default: return
        }
        b()
    }
    c()
}
func growing() { switch makeGrowing() { case .first: a(); case .second(let o): use(o) }; d() }
func ~= (_ key: Key, _ o: Obj) -> Bool { same(key.o, o) }
struct Key { let o: Obj }
func comparing(_ key: Obj) { switch make() { case Key(o: key): a(); case Key(o: make()): b(); default: c() } }
func comparingAll(_ key: Obj) {
    switch makeShape() {
    case .one(Key(o: key)): a()
    case .one(let o): use(o)
    case .two(let o, Key(o: key)): use(o)
    default: c()
    }
}
func optional() { switch makeMaybe() { case let o?: use(o); case .none: a() } }
func generic<T>(_ like: T) { switch makeEither(like) { case .left(let t): a(); useAny(t); case .right(let o) where check(o): use(o); case .right: b() }; d() }
func genericShared<T>(_ like: T) { switch pairOf(like) { case (.left(let t), _), (_, .left(let t)): useAny(t); default: b() }; d() }
func genericIf<T>(_ like: T) { if case .left(let t) = makeEither(like) { useAny(t) } else { b() } }
func nested() {
    switch makeShape() {
    case .one(let o):
        switch makePlain() { case .red: use(o); fallthrough; case .green: a(); default: b() }
        fallthrough
    default: c()
    }
}
func returning() -> Obj { switch makeShape() { case .one(let o): return o; default: return make() } }

func throwing() throws { let o = make(); if yes() { throw makeBad() }; use(o) }
func throwingTyped() throws(Bad) { throw makeBad() }
func passing() throws -> Obj { let o = make(); defer { _ = o }; return try mayFail() }
func catchAll() { do { let o = try mayFail(); use(o); try fail(); a() } catch { b() }; d() }
func catchTyped() { do throws(Bad) { let k = try mayFailBad(); use(k) } catch { switch error { case .small: a(); case .large(let o): use(o) } }; d() }
func catchWhere() throws { do { try fail() } catch _ where yes() { a() }; d() }
func catchNothing() { do { a() }; b() }
func doBlock() { block: do { let o = make(); if check(o) { break block }; a() }; b() }
func maybe() -> Obj? { try? mayFail() }
func maybeOfMaybe() -> Obj? { try? mayFailMaybe() }
func maybeVoid() { try? fail(); a() }
func rethrowInCatch() throws { do { try fail() } catch { a(); throw error } }
func catchInLoop() { while yes() { do { try fail(); break } catch { if no() { continue }; a() }; b() }; d() }
func deferAndThrow() throws { defer { a() }; let o = try mayFail(); defer { b() }; try fail(); use(o) }
func noError() -> Obj? { try? make() }

func catchCase() { do { try failBad() } catch Bad.large(let o) { use(o) } catch is Bad { a() } catch { b() }; d() }
func catchCaseAll() { do { try failBad() } catch let bad as Bad where yes() { a(); if false { print(bad) } } catch Bad.small { c() } catch _ { b() }; d() }
func catchSome() throws { let k = make(); do { let o = make(); try failBad(); use(o) } catch Bad.large(let p) where check(p) { use(p) }; use(k) }
func objectsOf() { switch makeOne() { case let s as Sub where yes(): a(); if false { print(s) }; case is Sub: b(); case let o: use(o) }; d() }
func ifIs() { if case is Sub = makeOne() { a() } else { b() } }
func ifAs() { if case let s as Sub = makeOne() { a(); if false { print(s) } } else { b() } }
func anyValue() {
    switch makeAny() {
    case let o as Obj: use(o)
    case Shape.one(let p): use(p)
    case let s as Shape: a(); if false { print(s) }
    default: b()
    }
    d()
}
func inTuple() {
    switch makePair() {
    case (.one(let s as Sub), .one(let t as Sub)): a(); if false { print(s, t) }
    case (.one(let o), _): use(o)
    default: b()
    }
    d()
}
func shared() { switch makeAny() { case let o as Obj where yes(), Shape.one(let o): use(o); default: b() }; d() }

func with(_ body: (Obj) -> Void) { let o = Obj(); body(o); leave(); fflush(stdout); _exit(0) }
import Darwin

run("ifElse") { ifElse(); leave() }
run("ifLet") { ifLet(); leave() }
run("ifSeveral") { ifSeveral(); leave() }
run("ifCase") { ifCase(); leave() }
run("guardLet") { leave(guardLet()) }
run("guardCase") { guardCase(); leave() }
run("countDown") { countDown(); leave() }
run("whileLet") { whileLet(); leave() }
run("repeatUntil") { repeatUntil(); leave() }
run("labelled") { labelled(); leave() }
run("forIn") { forIn(); leave() }
run("forCaseWhere") { forCaseWhere(); leave() }
run("deferred") { deferred(); leave() }
run("deferredInLoop") { deferredInLoop(); leave() }
run("deferredReturn") { leave(deferredReturn()) }
run("pick") { leave(pick()) }
run("pickNumber") { leave(pickNumber()) }
run("value") { value(); leave() }
run("valueOfSwitch") { leave(valueOfSwitch()) }
run("nestedValue") { leave(nestedValue()) }
run("plain") { plain(); leave() }
run("bools") { bools(); leave() }
run("shapes") { shapes(); leave() }
run("bindings") { bindings(); leave() }
run("wheres") { wheres(); leave() }
run("several") { several(); leave() }
run("severalWhere") { severalWhere(); leave() }
run("whole") { whole(); leave() }
run("wholeVar") { wholeVar(); leave() }
run("pairs") { pairs(); leave() }
run("trees") { trees(); leave() }
run("falling") { falling(); leave() }
run("fallingValues") { fallingValues(); leave() }
run("breaking") { breaking(); leave() }
run("growing") { growing(); leave() }
run("comparing") { with(comparing) }
run("comparingAll") { with(comparingAll) }
run("optional") { optional(); leave() }
run("generic") { with(generic) }
run("genericShared") { with(genericShared) }
run("genericIf") { with(genericIf) }
run("nested") { nested(); leave() }
run("returning") { leave(returning()) }
run("throwing") { attempt { try throwing() } }
run("throwingTyped") { attempt { try throwingTyped() } }
run("passing") { attempt { try passing() } }
run("catchAll") { catchAll(); leave() }
run("catchCase") { catchCase(); leave() }
run("catchCaseAll") { catchCaseAll(); leave() }
run("catchTyped") { catchTyped(); leave() }
run("catchWhere") { attempt { try catchWhere() } }
run("catchSome") { attempt { try catchSome() } }
run("catchNothing") { catchNothing(); leave() }
run("doBlock") { doBlock(); leave() }
run("maybe") { leave(maybe()) }
run("maybeOfMaybe") { leave(maybeOfMaybe()) }
run("maybeVoid") { maybeVoid(); leave() }
run("rethrowInCatch") { attempt { try rethrowInCatch() } }
run("catchInLoop") { catchInLoop(); leave() }
run("deferAndThrow") { attempt { try deferAndThrow() } }
run("noError") { leave(noError()) }
run("objects") { objectsOf(); leave() }
run("ifIs") { ifIs(); leave() }
run("ifAs") { ifAs(); leave() }
run("anyValue") { anyValue(); leave() }
run("inTuple") { inTuple(); leave() }
run("shared") { shared(); leave() }

func idleWhere() { switch makeShape() { case _ where yes(): a(); default: b() } }
func loopAny() { for _ in List() { a(); if yes() { break } }; b() }
func loopKey(_ key: Obj) { for case Key(o: key) in List() { a() }; b() }
func guardOrder() { guard case (.two(let x, _), let y) = makePair() else { a(); return }; b(); if false { print(x, y) } }
func done() {
    switch makeDone() { case .left(()) where yes(): a(); case .left: b(); case .right(.large(let o)): use(o); case .right: c() }
    d()
}
func doneValue() {
    switch makeDone() { case .left(let v): a(); _ = v; fallthrough; case .left(let v) where no(): b(); _ = v; default: c() }
    if case .left(let w) = makeDone() { d(); _ = w }
}
func nothingAtAll() { switch a() { case () where no(): b(); case let v where yes(): c(); _ = v; case _: d() } }
func literals() {
    guard true else { a(); return }
    if false { a() } else { b() }
    if true { c() } else { a() }
    while false { a() }
    repeat { d(); if yes() { continue }; c() } while false
    while true { if yes() { break }; a() }
    b()
}
func maybeMaybe() {
    switch makeMaybeMaybe() {
    case .some(.some(let o)) where yes(): use(o)
    case .some(.none): a()
    case .some(.some(let p)): b(); use(p)
    case .none: c()
    }
    d()
}
func ifMaybeMaybe() {
    if case .some(.some(let o)) = makeMaybeMaybe() { use(o) } else { a() }
    if case .some(.none) = makeMaybeMaybe() { b() } else { c() }
}
func chain<T>(_ like: T) {
    switch makeChain(like) {
    case .end: a()
    case .link(let x, .end): useAny(x)
    case .link(let x, .link(let y, let rest)) where yes(): useAny(y); useAny(x); if false { print(rest) }
    case .link(_, let rest): b(); if false { print(rest) }
    }
    d()
}
func ifChain<T>(_ like: T) { if case .link(let x, .link(let y, _)) = makeChain(like) { useAny(y); useAny(x) } else { a() } }
func tryInTry() -> Obj? { try? (check(mayFail()) ? mayFail() : mayFail()) }
func tryInCatch() { do { try fail() } catch _ { if let o = try? mayFail() { use(o) } else { b() } }; d() }
func forceInDo() { do { try fail(); let o = try! mayFail(); try fail(); use(o) } catch _ { b() }; d() }
func forceInTry() -> Obj? { try? (yes() ? (try! mayFail()) : mayFail()) }
func orStop() -> Obj { let k = make(); return if yes() { k } else { stop() } }
func orThrow() throws -> Obj { let k = make(); let o = if yes() { k } else { throw makeBad() }; use(o); return o }
func orThrowAny<T>(_ x: T) throws -> T { let y = if yes() { x } else { throw makeBad() }; useAny(y); return y }
func orReturn() -> Obj {
    let k = make()
    outer: while yes() {
        inner: switch makeMaybe() { case let o?: defer { use(o) }; if no() { break inner }; return o; default: break outer }
        a()
    }
    return k
}
func throwInCatch() {
    do {
        do { try failBad() } catch let bad as Bad where yes() { a(); if false { print(bad) }; throw makeBad() } catch { b(); throw error }
    } catch is Bad { c() } catch _ { d() }
}
func catchInCatch() throws {
    do { try fail() } catch let error where yes() { do { try failBad(); a() } catch Bad.small { throw error } }
    d()
}
func typedToAny() throws { let k = make(); let o = try mayFailBad(); use(o); _ = k }
func typedInMaybe() -> Obj? { try? mayFailBad() }
func deferInCatch() {
    outer: while yes() { do { defer { a() }; try fail(); continue outer } catch _ { defer { b() }; if no() { break outer }; c() } }
    d()
}
func whereThrows() throws {
    switch makeShape() { case .one(let o) where try checkFails(o): use(o); case _ where try yesFails(): a(); default: b() }
    d()
}
func loopInDefer() {
    defer { loop: for o in List() { switch makePlain() { case .red: use(o); fallthrough; default: break loop } } }
    if yes() { return }
    a()
}
func outOfAll() throws -> Obj {
    let k = make()
    outer: for o in List() {
        do {
            defer { use(k) }
            switch makeMaybe() { case let p?: try fail(); return p; default: continue outer }
        } catch _ where no() { return o }
    }
    return k
}
func manyWays(_ key: Obj) {
    switch makePair() {
    case (.one(let o), _) where yes(), (_, .one(let o)) where no(), (.two(_, let o), _): use(o); fallthrough
    case (.empty, .empty): a(); fallthrough
    default: b()
    }
    d()
}

run("idleWhere") { idleWhere(); leave() }
run("loopAny") { loopAny(); leave() }
run("loopKey") { with(loopKey) }
run("guardOrder") { guardOrder(); leave() }
run("done") { done(); leave() }
run("doneValue") { doneValue(); leave() }
run("nothingAtAll") { nothingAtAll(); leave() }
run("literals") { literals(); leave() }
run("maybeMaybe") { maybeMaybe(); leave() }
run("ifMaybeMaybe") { ifMaybeMaybe(); leave() }
run("chain") { with(chain) }
run("ifChain") { with(ifChain) }
run("tryInTry") { leave(tryInTry()) }
run("tryInCatch") { tryInCatch(); leave() }
run("forceInDo") { forceInDo(); leave() }
run("forceInTry") { leave(forceInTry()) }
run("orStop") { leave(orStop()) }
run("orThrow") { attempt { try orThrow() } }
run("orReturn") { leave(orReturn()) }
run("throwInCatch") { throwInCatch(); leave() }
run("catchInCatch") { attempt { try catchInCatch() } }
run("typedToAny") { attempt { try typedToAny() } }
run("typedInMaybe") { leave(typedInMaybe()) }
run("deferInCatch") { deferInCatch(); leave() }
run("whereThrows") { attempt { try whereThrows() } }
run("loopInDefer") { loopInDefer(); leave() }
run("outOfAll") { attempt { try outOfAll() } }
run("manyWays") { with(manyWays) }
