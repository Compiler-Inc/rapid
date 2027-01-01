func run() {
    var s = Settings()
    s.entry.weight = 4
    print(s.entry.key, s.entry.weight, s.$entry.reads)
    print(s.pairs["a"]!, s.pairs.count)
    print(s.ratio, s.$ratio.reads)
    print(s.pick as Any)
    print(Store().both)
    print(locals(5))
}

run()
