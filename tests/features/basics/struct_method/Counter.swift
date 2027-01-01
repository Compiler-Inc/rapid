struct Counter {
    var count: Int

    func plus(_ n: Int) -> Int {
        return count + n
    }

    mutating func bump(_ n: Int) {
        count += n
    }
}
