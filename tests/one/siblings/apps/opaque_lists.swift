struct Holder<T: Sealed> { var what: T; var all: some Sequence { [what.sealedAgain().mark(), sealed().mark()] } }
func run() {
    var list = [sealed()]
    list.append(sealed())
    print(list.map { $0.inside }, list.count, ["k": sealedInt()]["k"]!.inside)
    print([sealedMaybe(true), sealedMaybe(false)].compactMap { $0?.inside }, Array(Holder(what: sealedInt()).all))
    for s in squares(3) { print(s + 1) }
    print(squares(4).reduce(0, +), squares(5).map { $0 + 1 }.count)
    let give = sealed as () -> _
    print(give().inside, type(of: give()))
}
