let timing = Timing()
for ending in [Ending.done, .stopped, .otherUser] {
    for line in try timing.record(ending, phases: Phases(hot: 3, cold: 4), isInitial: ending == .done) { print(line) }
}
