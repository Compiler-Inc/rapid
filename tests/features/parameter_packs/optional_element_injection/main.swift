func record<each U>(_ first: (some Any)?, _ rest: repeat (each U)?) {
    print(first != nil)
    repeat print((each rest) != nil)
}

func gather<T, each U>(_ first: T, _ rest: repeat each U) {
    record(true, first, repeat each rest)
}
gather(17, "x", false, nil as Int?)
gather(31)
