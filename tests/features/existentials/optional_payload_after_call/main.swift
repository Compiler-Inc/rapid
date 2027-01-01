protocol P {}
struct A: P {}
struct Token<Element: P> {}
func get<T>(_ t: Token<T>) -> T? { nil }
func relay(_ arg: Token<A>) -> Any? {
    return get(arg)
}
func relay2<T: P>(_ arg: T) -> T? { arg }
func send(_ arg: A) -> Any? {
    return relay2(arg)
}
print(relay(Token()) == nil, send(A()) is A)
