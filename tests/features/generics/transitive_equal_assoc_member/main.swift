@available(macOS 13.0, *)
struct TimerState<ClockType: _Concurrency.Clock, InstantType: InstantProtocol>
    where ClockType.Duration == Duration, ClockType.Instant == InstantType {
    var clock: ClockType
    var threshold: Duration = .seconds(15)
    mutating func exceeded(_ start: ClockType.Instant) -> Bool {
        let elapsed: ClockType.Duration = start.duration(to: clock.now)
        return elapsed > threshold
    }
    mutating func exceededDirect(_ start: ClockType.Instant) -> Bool {
        start.duration(to: clock.now) > threshold
    }
}
print("ok")
