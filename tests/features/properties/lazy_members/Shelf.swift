struct Shelf {
    var width: Int
    let trace: Trace

    lazy var capacity: Int = trace.note("capacity") + width * 10

    init(width: Int, trace: Trace) {
        self.width = width
        self.trace = trace
    }
}

func readTwice(_ archive: Archive) -> Int {
    return archive.index + archive.index
}

func capacity(_ shelf: inout Shelf) -> Int {
    shelf.width += 1
    return shelf.capacity
}
