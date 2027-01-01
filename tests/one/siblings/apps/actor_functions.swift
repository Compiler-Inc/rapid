final class Mine: Speaker<Int> { override func show(_ t: Int, on place: @MainActor (Int) -> Int) -> Int { super.show(t + 1, on: place) } }
func run() {
    let m = Mine()
    m.now { }
    m.now({ }, orFail: { _ in })
    print(m.show(4) { $0 })
}
