struct SliceView: ~Escapable {
    var start: Int
    var length: Int

    @_lifetime(immortal)
    init(start: Int, length: Int) {
        self.start = start
        self.length = length
    }

    @_lifetime(copy self)
    func droppingFirst(_ n: Int) -> Self {
        SliceView(start: start + n, length: length - n)
    }

    @_lifetime(copy self)
    mutating func trimFirst(_ n: Int) -> Self {
        let head = SliceView(start: start, length: n)
        self = self.droppingFirst(n)
        return head
    }
}

func advance(_ view: inout SliceView, by n: Int) {
    view = view.droppingFirst(n)
}

func runAll() {
    var v = SliceView(start: 0, length: 10)
    let h = v.trimFirst(3)
    advance(&v, by: 2)
    print(h.start, h.length, v.start, v.length)
}
