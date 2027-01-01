print(await run(20))
// Tasks that nobody waits for may still hold some.
for _ in 0..<400 where Probe.count != 0 { try? await Task.sleep(nanoseconds: 5_000_000) }
print("live", Probe.count)
