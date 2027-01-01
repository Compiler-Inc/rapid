struct Timeline {
    private var events: [any Event] = []
    var latest: (any Event)?

    mutating func add(_ event: any Event) {
        var index = events.count
        while index > 0 && events[index - 1].minute > event.minute {
            index -= 1
        }
        events.insert(event, at: index)
        latest = event
    }

    func lines(after minute: Int) -> [String] {
        var result: [String] = []
        for event in events where event.minute > minute {
            result.append("\(event.minute)' \(event.text())")
        }
        return result
    }
}
