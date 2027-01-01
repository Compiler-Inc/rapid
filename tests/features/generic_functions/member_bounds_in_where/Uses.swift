func naps() async throws {
    try await nap(for: .milliseconds(1), clock: ContinuousClock())
    try await nap(for: .milliseconds(1), clock: SuspendingClock())
    print(same(.seconds(2), ContinuousClock()))
}

func types() async throws {
    let nap = Nap(clock: ContinuousClock(), length: .milliseconds(1))
    print(nap.total, try await nap.go(.milliseconds(2)))
    print(try await Holder(clock: ContinuousClock()).go(.milliseconds(3)))
}

func tasks() async throws {
    try await Task.sleep(for: Duration.milliseconds(1))
    try await Task.sleep(for: Duration.milliseconds(2), tolerance: .milliseconds(1))
    print("slept")
}
