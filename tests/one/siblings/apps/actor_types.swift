final class Screen: Presenter {
    override var done: (@MainActor (Int) -> Void)? {
        get { super.done }
        set { print("done is set"); super.done = newValue }
    }
}
@MainActor final class Label { func show(_ n: Int) { print("show", n) } }
struct Lost: Error {}
@MainActor func use() {
    let screen = Screen(), label = Label()
    screen.run { print("work") }
    let fail = screen.run({ throw Lost() }, orFail: { print("failed", $0) })
    let bound = screen.bind(toMain: Label.show, whileExists: label)
    let first = onMain { print("on main") }
    let steps = Steps { "step \($0)" }
    let step = plain({ "plain \($0)" }, { $0 + 1 })
    screen.done = { print("done", $0) }
    let done = screen.done, inner = steps.step
    print(screen.works.count)
    first()
    fail(Lost())
    bound(7)
    done?(3)
    print(inner(1), step(2))
}
func run() { MainActor.assumeIsolated { use() } }
