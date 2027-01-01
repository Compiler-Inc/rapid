/* A literal beside an Optional takes the type of the Optional, a value stays what it is. */
func literalBesideOptional(_ first: Bool, _ n: Int?, _ d: Double?, _ s: String?) {
    let a: Any = first ? 1 : n
    let b: Any = first ? n : 1
    let c: Any = first ? 1 : d
    let e: Any = first ? 2.5 : n
    let f: Any = first ? "text" : s
    let g: Any = first ? -1 : n
    let h: Any = first ? true : s
    show("literal, Int?", a); show("Int?, literal", b); show("whole, Double?", c); show("float, Int?", e)
    show("text, String?", f); show("minus, Int?", g); show("true, String?", h)
}

func valueBesideOptional(_ first: Bool, _ n: Int, _ o: Int?, _ s: String?) {
    let a: Any = first ? n : o
    let b: Any = first ? o : n
    let c: Any = first ? o : s
    let e: Any = first ? n : s
    show("Int, Int?", a); show("Int?, Int", b); show("Int?, String?", c); show("Int, String?", e)
}

func literals(_ first: Bool, _ d: Double, _ n: Int) {
    let a: Any = first ? 1 : 2.5
    let b: Any = first ? 1 : d
    let c: Any = first ? "one" : 1
    let e: Any = first ? 1 : 2
    let f: Any = first ? nil : n
    show("1, 2.5", a); show("1, Double", b); show("text, 1", c); show("1, 2", e); show("nil, Int", f)
}

func classes(_ first: Bool, _ cat: Cat, _ dog: Dog) {
    let a: Any = first ? cat : dog
    let b: Any = first ? cat : Card(title: "x")
    show("two classes", (a as? Animal)?.sound() ?? "none"); show("class, struct", b is Cat)
}

func inOptionalBox(_ first: Bool, _ n: Int, _ o: Int?, _ d: Double?) {
    let a: Any? = first ? 1 : o
    let b: Any? = first ? n : o
    let c: Any? = first ? 1 : d
    let e: Any? = first ? "x" : nil
    for x in [a, b, c, e] { if let x { show("some", x) } else { print("none") } }
}

func inProtocolBox(_ first: Bool, _ n: Int, _ s: String) {
    let a: any Priced = first ? 1 : s
    let b: any Priced = first ? "four" : n
    print(type(of: a), a.price, type(of: b), b.price)
}
