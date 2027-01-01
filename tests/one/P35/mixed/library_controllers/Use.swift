import AppKit
import Kit

@MainActor func useFlows() {
    let n = Names(root: ["a", "b"])
    _ = n.view
    print(n.steps, n.shown, n.title2, n.isViewLoaded)
    let base: Flow<[String]> = n
    base.push("base")
    print(base.steps.count, base is Names, (base as NSViewController).children.count)
    let p = Pairs(root: (1, 2))
    p.swap()
    print(p.steps, p.swapped ?? 0)
    let plain = Flow(root: 3.5)
    plain.push("x")
    print(plain.steps, plain.root)
}

@MainActor func usePanels() {
    let b = Button(frame: NSRect(x: 0, y: 0, width: 10, height: 20))
    b.tapped(nil)
    b.perform(#selector(Panel.tapped(_:)), with: nil)
    print(b.count, b.label, b.isFlipped, b.history(), b.frame.width)
    let p = Plain(frame: .zero)
    p.count = 4
    print(p.history(), p.isFlipped, p.superclass === Panel.self)
}

@MainActor func useFeeds() {
    let feeds = [Feed(), OwnFeed()]
    for f in feeds {
        f.ask(NSCache())
        print(f.seen, f, (f as NSObject).description)
    }
    let n = Names(root: [])
    n.viewDidLoad()
    (n as Flow<[String]>).viewDidLoad()
    print(n.steps)
}
