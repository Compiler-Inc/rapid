import Foundation

let origin = Date(timeIntervalSince1970: 1_700_000_000)
var roster = Roster(origin: origin)
print(roster.latestEnd() == .distantPast)
roster.add("late", hour: 9.5, hours: 6)
roster.add("early", hour: -2, hours: 8)
roster.add("mid", hour: 4, hours: 7.25)
print(roster.ordered())
for shift in roster.shifts {
    print(shift.name, shift.start.timeIntervalSince1970, shift.end.timeIntervalSince(origin))
}
print(roster.shifts[0].overlap(with: roster.shifts[2]), roster.shifts[0].overlap(with: roster.shifts[1]))
print(roster.name(at: origin - 7200) ?? "nobody", roster.name(at: origin + 86400) ?? "nobody")
print(roster.latestEnd().timeIntervalSince1970, origin.distance(to: roster.latestEnd()))
