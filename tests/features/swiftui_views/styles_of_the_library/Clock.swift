import SwiftUI

// `.animation` is a member of the protocol that TimelineView asks of its own parameter.
struct Clock: View {
    var still: Bool

    var body: some View {
        VStack {
            TimelineView(.animation) { _ in Color.red.frame(width: 10, height: 10) }
            TimelineView(.animation(minimumInterval: 0.5, paused: still)) { _ in Color.red.frame(width: 20, height: 10) }
            TimelineView(.periodic(from: Date(timeIntervalSince1970: 0), by: 60)) { _ in Color.red.frame(width: 30, height: 10) }
            TimelineView(.everyMinute) { _ in Color.red.frame(width: 40, height: 10) }
        }
    }
}

func dates<S: TimelineSchedule>(_ schedule: S, from start: Date) -> [Double] {
    var all: [Double] = []
    for date in schedule.entries(from: start, mode: .normal) {
        all.append(date.timeIntervalSince1970)
        if all.count == 3 { break }
    }
    return all
}
