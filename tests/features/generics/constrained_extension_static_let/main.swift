if case let .loaded(values, err) = Loadable<[String]>.items {
    print(values.joined(separator: ","), err ?? "nil")
}
print(Loadable<[String]>.countPrivate())
print(Holder().pair.0, Holder().pair.1, Int.doubled)
