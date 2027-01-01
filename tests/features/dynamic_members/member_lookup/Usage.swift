func fill(_ record: inout Record) -> String {
    record.height = 190
    record.age = 33
    record.age += 9
    let missing: Int = record.weight
    let text: String = record.color
    let age: Int = record.age
    return "\(record.name) \(age) \(missing) \(text) \(record.size)"
}

func grow(_ proxy: Proxy) -> Double {
    proxy.width *= 3
    proxy.sides += 2
    proxy.title = proxy.title + "+"
    return proxy.width + Double(proxy.sides)
}
