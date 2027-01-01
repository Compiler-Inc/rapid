struct Box<A> { let value: A }

func convert<T, U>(_ input: Box<T>, _ f: @escaping (T) -> U) -> Box<U> {
    return Box(value: f(input.value))
}

func pair<A, B>(_ a: Box<A>, _ b: Box<B>) -> Box<(A, B)> {
    return Box(value: (a.value, b.value))
}

func reduce<A, B, C>(_ a: Box<A>, _ b: Box<B>, _ f: @escaping (A, B) -> C) -> Box<C> {
    return convert(pair(a, b), f)
}

print(reduce(Box(value: 4), Box(value: 3), { $0 - $1 }).value)
