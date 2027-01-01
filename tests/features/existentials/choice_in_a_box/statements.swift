/* With if and switch each branch goes into the box on its own. */
func byIf(_ first: Bool, _ n: Int, _ o: Int?, _ d: Double?) {
    let a: Any = if first { 1 } else { o }
    let b: Any = if first { 1 } else { d }
    let c: Any = if first { n } else if o == nil { 2.5 } else { "text" }
    let e: Any = if first { 1 } else { 2.5 }
    show("if 1, Int?", a); show("if 1, Double?", b); show("if three", c); show("if 1, 2.5", e)
}

func bySwitch(_ k: Int, _ o: Int?, _ s: String?) {
    let a: Any = switch k {
    case 0: 1
    case 1: o
    case 2: 2.5
    default: s
    }
    show("switch", a)
}
