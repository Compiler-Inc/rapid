struct Mine: Aged {
    let name: String
    func again(_ go: @escaping @Sendable (Int) -> Void) { go(name.count) }
}
class Junior: Senior {
    override func run(_ go: @Sendable (Int) -> Void) { super.run(go); go(11) }
}
@MainActor func run() {
    let show: @Sendable (Int) -> Void = { print("got", $0) }
    let elder = Elder("e", show), mine = Mine(name: "mine")
    print(elder.after(show), mine.after(show))
    elder.here { print("here") }
    elder.told(show)
    mine.both(1, "two")
    print(elder.step(1), elder[{ $0 * 2 }])
    elder.last?(8)
    Elder.Inner().within(show)
    First().turn(show)
    First().fresh(show)
    Second().turn(show)
    mine.again(show)
    let senior = Junior()
    senior.then = show
    senior.then?(10)
    senior.run(show)
}
