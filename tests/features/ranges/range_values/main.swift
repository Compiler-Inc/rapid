let shifts = [
    Shift(name: "early", hours: 6..<14),
    Shift(name: "day", hours: 9..<17),
    Shift(name: "night", hours: 17..<23),
    Shift(name: "off", hours: 8..<8),
]
print(covering(shifts, 6), covering(shifts, 13), covering(shifts, 14), covering(shifts, 23))
print(overlapText(shifts[0], shifts[1]), overlapText(shifts[1], shifts[2]), separator: ", ")
print(shifts[3].hours.isEmpty, shifts[2].hours, (3...3).count)
print(clamp(9.5, closed(4, -2.5)), clamp(-7, closed(4, -2.5)), clamp(1.25, closed(-2.5, 4)))
print(matches(4), matches(5), matches(10))
print(Array(-2...2), (1..<6).reversed().map { $0 * 10 }, (0..<4) == 0..<4)
