let count = 3
switch count {
case 1...:
    let base = 2
    func add(_ n: Int) -> Int { base + n }
    print(add(count))
default:
    break
}
