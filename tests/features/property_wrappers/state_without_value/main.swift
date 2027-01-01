@MainActor
func run() {
    print(Row().shown, Row(note: "a").shown, Row(size: 5).shown)
    print(Written().shown, Written(note: "b", other: nil).shown, Written(twice: .some(nil), forced: "c").shown)
    print(Mixed<String>(mark: nil).shown, Mixed(value: 2.5, mark: 7).shown, Mixed(value: "v", mark: 1).shown)
    print(Own(size: 2).shown, Own(note: "d").shown)
    print(rowsOfThisFile())
}

run()
