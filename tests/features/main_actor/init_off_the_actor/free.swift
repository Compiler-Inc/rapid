struct Made: Sendable { let box: Box; let holder: Holder; let sub: Sub; let pair: Pair }
nonisolated func makeFree() -> Made {
    let box = Box(free: 10)
    take("box")
    let holder = Holder(free: 11)
    take("holder")
    let sub = Sub(free: 12)
    take("sub")
    let pair = Pair(free: 13)
    take("pair")
    return Made(box: box, holder: holder, sub: sub, pair: pair)
}
