func sum(_ work: ((Int, Int)) -> Int, _ pair: (Int, Int)) -> Int {
    return work(pair)
}
