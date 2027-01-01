import Kit

func usePresenters() {
    let c = Counter()
    c.take(.open)
    print(c.perform(.close(3)), c.state, c.closed, c.events.all, c.title, c.failed(Oops()))
    let base: Presenter<Int, Tap, String> = c
    base.take(.close(1))
    print(base.title, c.closed, type(of: base).name(), Presenter<Int, Tap, String>.name())
    let low = Lowest(state: 7)
    low.take("a"); low.limit = 4
    print(low.fresh(), low.state, low.last ?? "none", low.limit, (low as Middle<String>).perform("b"))
    let plain = Presenter<String, Int, Int>(state: "s")
    plain.set("t"); print(plain.state, plain.perform(3), plain.title)
}

func useShapes() {
    let s = Square(name: "sq")
    print(s.area(), s.twice(), s.size, s.name)
    let n = Named(size: 3)
    print(n.size, n.name, n.more, n.twice())
    let t: Shape = s
    print(t.area())
}
