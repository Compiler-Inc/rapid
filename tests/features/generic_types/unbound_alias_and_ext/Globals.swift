let topHolder: Holder = Holder(value: 7)
let topPlace: Holder<_> = Holder(value: 9)

func runAliases() -> String {
    let a: ChainedHolder<Int> = Holder(value: 3)
    let b: ListAlias<Int> = [1, 2, 3]
    let c = a.copy()
    return "\(topHolder.value) \(topPlace.value) \(c.value) \(b.count)"
}
