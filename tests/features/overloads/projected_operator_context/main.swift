func pause(_ delay: Duration) async throws {
    try await Task.sleep(until: .now + delay, clock: .continuous)
}
try await pause(.zero)
print(1)
