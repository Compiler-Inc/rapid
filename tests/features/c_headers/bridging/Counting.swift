final class Numbers {
    private let counter: OpaquePointer
    init(from start: Int32) { counter = counter_new(start) }
    deinit { counter_free(counter) }
    func next() -> Int { Int(counter_next(counter)) }
}

func made() -> Int32 { readings_made() }
