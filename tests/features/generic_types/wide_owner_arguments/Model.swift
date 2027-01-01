struct Record<A, B, C, D, E, F, G, H, I, J> {
    let flag: I
    let value: J

    func last() -> J { value }

    static func pair(_ flag: I, _ value: J) -> Self {
        Self(flag: flag, value: value)
    }
}

enum Choice<A, B, C, D, E, F, G, H, I, J> {
    case item(I, J)
}

struct Scope<A, B, C, D, E, F, G, H> {
    struct Item<Value> {
        let value: Value
    }
}
