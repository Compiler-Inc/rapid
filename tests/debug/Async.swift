actor Store {
    var count = 0
    func add(_ n: Int) async -> Int {
        count += n
        await Task.yield()
        let r = await deeper(count)
        return r
    }
}
func deeper(_ n: Int) async -> Int {
    await Task.yield()
    let limit = Int.max
    return limit + n
}
func outerAsync(_ n: Int) async -> Int {
    let s = Store()
    let v = await s.add(n)
    return v + 1
}
func crashAsync() async -> Int {
    let v = await outerAsync(5)
    return v - 1
}
