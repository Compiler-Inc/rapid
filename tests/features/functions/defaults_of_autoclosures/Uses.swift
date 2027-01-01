func useLazy() {
    print(now(), now(4))
    let f = later(); print(f().n, f().n)
    print(first() as Any, first([2.5]) as Any)
    print(caught(), Source().get(), Source(tag: "x").get(), Source("k").get(), type(of: Source()))
}
func useLiterals() {
    print(text(), text(times: 3), text(5))
    print(many(), many([true]), table(), table([1: "b"]))
    print(made(), made { "s" }, both(), both((2.5, true)))
}
