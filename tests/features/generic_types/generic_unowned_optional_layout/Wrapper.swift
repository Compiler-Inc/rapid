class Owner {
    let tag: String
    init(tag: String) { self.tag = tag }
}

struct Wrapper<Payload> {
    let payload: Payload
    unowned let owner: Owner
}

func makeWrapper<T>(_ value: T, owner: Owner, present: Bool) -> Wrapper<T>? {
    guard present else { return nil }
    return Wrapper(payload: value, owner: owner)
}
