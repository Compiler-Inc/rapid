struct None {}
func empties(_ u: Void, _ n: None) -> None { let e = n; return e }
@main struct M { static func main() { let r = empties((), None()); print(type(of: r)) } }
