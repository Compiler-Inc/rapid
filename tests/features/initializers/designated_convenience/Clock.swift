class Clock {
    let hours: Int
    let minutes: Int
    var label: String

    init(hours: Int, minutes: Int, label: String) {
        self.hours = hours
        self.minutes = minutes
        self.label = label
        print("designated \(hours):\(minutes)")
    }

    convenience init(totalMinutes: Int) {
        self.init(hours: totalMinutes / 60, minutes: totalMinutes % 60, label: "total")
        label += " \(totalMinutes)"
    }

    convenience init() {
        self.init(totalMinutes: 754)
        label = "noon-ish"
    }
}
