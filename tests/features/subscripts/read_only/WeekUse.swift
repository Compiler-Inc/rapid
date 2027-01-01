struct Schedule {
    var weeks: [Week]

    subscript(week: Int, day: Int) -> Int {
        return weeks[week][day]
    }
}

func weekend(_ week: Week) -> Int {
    return week[5] + week[6]
}

func difference(_ schedule: Schedule, on day: Int) -> Int {
    return schedule[1, day] - schedule[0, day]
}
