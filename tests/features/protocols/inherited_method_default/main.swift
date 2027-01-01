func inspect<T: Stamped>(_ item: T) {
    let (stamp, n) = item.attach(17)
    print(item.kind(), type(of: stamp), type(of: item[1]), n)
}

inspect(Counter<Int>())
inspect(Meter())
