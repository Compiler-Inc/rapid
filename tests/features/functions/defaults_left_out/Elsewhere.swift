func elsewhere() -> [String] {
    [
        describe(Book(title: "b", pages: 2)),
        describe(Book(title: "c", lent: true, note: "torn")),
        describe(Box(item: "x", more: ["y"])),
        describe(Box(item: 2.5, count: 4, spare: 1)),
    ]
}
