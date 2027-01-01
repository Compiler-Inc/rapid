protocol Doing {
    func go(_ step: Int) -> Int
    func stop() throws
}

struct Runner {
    var position: Int
}

extension Runner: Doing {
    func go(_ step: Int) -> Int {
        return position + step
    }
    func stop() throws {}
}
