func callEscaping(_ cb: @escaping (Int) -> Int, _ n: Int) -> Int {
    withoutActuallyEscaping(cb) { esc in
        let list: [(Int) -> Int] = [esc]
        return list[0](n)
    }
}

func callOptional(_ cb: ((Int) -> Int)?, _ n: Int) -> Int {
    guard let cb else { return -1 }
    return withoutActuallyEscaping(cb) { esc in
        let list: [(Int) -> Int] = [esc]
        return list[0](n)
    }
}

struct Holder {
    let cb: (Int) -> Int
}

func callStored(_ h: Holder, _ n: Int) -> Int {
    withoutActuallyEscaping(h.cb) { esc in
        let list: [(Int) -> Int] = [esc]
        return list[0](n)
    }
}
