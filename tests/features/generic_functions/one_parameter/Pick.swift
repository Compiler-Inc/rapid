func same<T>(_ value: T) -> T {
    return value
}

func choose<T>(_ first: T, _ second: T, takeFirst: Bool) -> T {
    return takeFirst ? first : second
}

func lastOr<T>(_ values: [T], _ fallback: T) -> T {
    if values.isEmpty {
        return fallback
    }
    return values[values.count - 1]
}

struct Parcel {
    var code: Int8
    var weight: Double
    var note: String
    var fragile: Bool
}
