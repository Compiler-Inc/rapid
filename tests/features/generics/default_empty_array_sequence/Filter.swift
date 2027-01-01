struct Filter {
    let names: [String]
    let counts: [Int]

    init(
        names: some Sequence<String> = [],
        counts: some Collection<Int> = []
    ) {
        self.names = Array(names)
        self.counts = Array(counts)
    }
}

func show(_ names: some Sequence<String> = []) -> Int {
    return Array(names).count
}
