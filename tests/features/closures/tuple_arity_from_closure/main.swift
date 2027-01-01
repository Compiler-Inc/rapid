struct Box<A> { let value: A }

func convert<T, U>(_ input: Box<T>, _ f: (T) -> U) -> Box<U> {
    return Box(value: f(input.value))
}

func pair<A, B>(_ a: Box<A>, _ b: Box<B>) -> Box<(A, B)> {
    return Box(value: (a.value, b.value))
}

func pair<A, B, C>(_ a: Box<(A, B)>, _ b: Box<C>) -> Box<(A, B, C)> {
    return convert(pair(a, b), { x, y in (x.0, x.1, y) })
}

print(pair(Box(value: (2, 3)), Box(value: 4)).value)
