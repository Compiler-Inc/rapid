extension Sealed where Inside == Int { func twice() -> Int { inside * 2 } }
func again<T: Sealed>(_ t: T) -> some Sealed { let w = t.sealedAgain(); return w }
func run() {
    print(sealed().inside, sealed().mark(), sealed(sealed()).inside, sealed(Open(2)).inside, sealedInt().inside + 1, sealedInt().twice())
    print(Open(4).sealedAgain().sealedAgain().mark(), again(again(sealed())).inside, type(of: again(Open(1))))
    let (part, list) = sealedParts(3)
    print(part.inside, list, list[0] == list[1], sealedMaybe(true)?.inside as Any, sealedMaybe(false) == nil)
    print(sealedGlobal.inside, sealedValue.inside, Safe(Open(9)).body.inside, Safe(sealed()).body.inside)
    print(Safe(Open(1))[4].inside, Safe<Open>.make().inside, Safe(Open(0)).kept.inside)
}
