struct Shown {
    let counts = Counts(), late = Late()
    var text: String { counts.tapped(3) + counts.words.joined() + late.tapped(4) + late.rows[0] }
}
func run() {
    let shown = Shown()
    print(shown.text)
    shown.counts.words.append("c")
    shown.late.rows += ["two"]
    print(shown.counts.words.count, shown.late.rows)
    shown.late.seen.insert(8)
    print(opened(), opened(5))
    print(pair(), pair("c"))
    print(shown.late.seen.count, shown.late.last["k"]! + 1)
}
