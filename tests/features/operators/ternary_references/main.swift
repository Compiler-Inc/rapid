func compare(_ rev: Bool) -> Int {
    let order: (Int, Int) -> Bool = rev ? (<) : (>)
    return [1, 8].sorted(by: order)[0]
}
print(compare(true), compare(false))
