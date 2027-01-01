final class Parcel {
    let name: String
    init(_ name: String) { self.name = name }
    deinit { print("-" + name) }
}

enum Load {
    case one(Parcel), two(Parcel, Parcel), none
}

func load(_ kind: Int) -> Load {
    kind == 0 ? .one(Parcel("a")) : kind == 1 ? .two(Parcel("b1"), Parcel("b2")) : .none
}
