final class AlarmClock: Clock {
    var alarm: Int

    init(hours: Int, alarm: Int) {
        self.alarm = alarm
        super.init(hours: hours, minutes: 5, label: "alarm")
    }

    override init(hours: Int, minutes: Int, label: String) {
        self.alarm = -1
        super.init(hours: hours, minutes: minutes, label: "alarm " + label)
    }

    convenience init(copying clock: Clock) {
        self.init(hours: clock.hours, minutes: clock.minutes, label: clock.label)
        alarm = clock.hours * 100
    }
}

func face(_ clock: Clock) -> String {
    return "\(clock.hours) \(clock.minutes) \(clock.label)"
}

func morning() -> Clock {
    return Clock(totalMinutes: 451)
}
