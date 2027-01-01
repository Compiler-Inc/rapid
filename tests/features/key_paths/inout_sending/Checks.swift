import Synchronization

func pickSub(_ s: inout sending Sub, _ first: Bool) -> Int {
    withSub(&s, first ? \.tag : \.extra)
}

func mutexReads() -> [String] {
    let m = Mutex(State(count: 7, label: "hi", note: "ok"))
    return [
        "\(m.withLock(\.count)) \(m.withLock(\.label)) \(m.withLock(\.note) ?? "nil")",
        "\(m.withLock((\.count))) \(m.withLock(readCount)) \(m.withLock(readLabel))",
    ]
}

func inoutConversions() -> [String] {
    var st = State(count: 3, label: "yo", note: nil)
    let typed: Int = withState(&st, \.count)
    let plain: Int = withPlainInout(&st, \.count)
    let optCount: Int? = withOpt(&st, \.count)
    let optNote: String?? = withOpt(&st, \.note)
    let bound: (inout sending State) -> sending Int = \.count
    let plainBound: (inout State) -> Int = \.count
    let dropSendingResult: (inout State) -> Int = readCount

    var sub = Sub(11, 22)
    let up1: Int = withSub(&sub, \Base.tag)
    let up2: Int = withSub(&sub, (\Base.tag))

    var box = Box(value: "packed")
    let unpacked: String = withBox(&box, \.value)

    return [
        "\(typed) \(plain) \(bound(&st)) \(plainBound(&st)) \(dropSendingResult(&st))",
        "\(optCount ?? -1) \((optNote ?? nil) ?? "none")",
        "\(up1) \(up2) \(pickSub(&sub, true)) \(pickSub(&sub, false))",
        unpacked,
    ]
}
