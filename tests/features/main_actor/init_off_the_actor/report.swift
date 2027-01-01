@MainActor func report(_ made: Made) {
    print(made.box.a, made.box.b, made.box.c, made.holder.later(), made.holder.other(), made.holder.sum)
    print(made.sub.a, made.sub.z, made.sub.k, made.pair.a, made.pair.b)
    take("reads")
    _ = Box()
    take("box")
    _ = Holder()
    take("holder")
    _ = Sub()
    take("sub")
    _ = Pair()
    take("pair")
}
