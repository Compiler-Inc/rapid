func runPlain(_ work: () -> Void) {
    work()
}

func runSendable(_ work: @Sendable () -> Void) {
    work()
}

func runEscaping(_ work: @escaping @Sendable () -> Void) {
    work()
}

func combine(_ work: @escaping (Int, Int) -> Int, _ a: Int, _ b: Int) -> Int {
    return work(a, b)
}
