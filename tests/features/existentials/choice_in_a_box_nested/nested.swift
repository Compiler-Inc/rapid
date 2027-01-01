func show(_ what: String, _ value: Any) { print(what, type(of: value), value) }

/* What a choice inside a choice settles on follows from all the branches. */
func nested(_ k: Int, _ n: Int, _ o: Int?, _ s: String) {
    let a: Any = k > 0 ? (k > 1 ? 1 : 2.5) : "a"
    let b: Any = k > 0 ? (k > 1 ? 1 : o) : 3
    let c: Any = k > 0 ? (k > 1 ? "x" : s) : s
    let d: Any = k > 0 ? n : (k > 1 ? 1 : 2)
    show("literals, text", a); show("Int?, literal", b); show("texts", c); show("whole", d)
}

func hashed(_ first: Bool, _ d: Double) {
    let a: AnyHashable = first ? 1 : d
    let b: AnyHashable = first ? 1 : 2.5
    print(type(of: a.base), a, type(of: b.base), b)
}
