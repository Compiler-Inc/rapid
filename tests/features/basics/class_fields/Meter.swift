final class Meter {
    var total: Int

    init(total: Int) {
        self.total = total
    }

    func add(_ n: Int) {
        total += n
    }
}
