func inspect<T>(_ value: inout T) {
    print(type(of: value))
}

var meta = Int.self
inspect(&meta)
print(meta == Int.self)
