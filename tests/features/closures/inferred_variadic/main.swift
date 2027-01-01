func store<T, U>(_ transform: @escaping ([T]) -> U) -> (T...) -> U {
    var saved: U?
    let read = { (values: T...) -> U in
        if let value = saved { return value }
        let value = transform(values)
        saved = value
        return value
    }
    return read
}

func total(_ values: [Int]) -> Int {
    return values.reduce(0, +)
}

let read = store(total)
print(read(3, 4, 5), read(6), read())

let add = { (base: Int, extras: Int...) -> Int in
    return base + total(extras)
}
print(add(5), add(5, 2), add(5, 2, 1))
