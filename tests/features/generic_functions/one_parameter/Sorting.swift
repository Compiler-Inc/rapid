func heavier(_ a: Parcel, _ b: Parcel) -> Parcel {
    return choose(a, b, takeFirst: a.weight > b.weight)
}

func finalWord(_ words: [String]) -> String {
    return lastOr(words, "nothing")
}

func roundTrip(_ number: Int, _ flag: Bool, _ small: Int8) -> String {
    return "\(same(number)) \(same(flag)) \(same(small))"
}
