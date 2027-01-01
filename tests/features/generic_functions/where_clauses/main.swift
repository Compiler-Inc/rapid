let monday = [Reading(station: "hill", degrees: -4), Reading(station: "port", degrees: 11), Reading(station: "dam", degrees: 6)]
let tuesday = [Reading(station: "port", degrees: 11), Reading(station: "hill", degrees: 4), Reading(station: "dam", degrees: 6)]
print(sharedReadings(monday, tuesday))
print(rangeText(monday))
print(rangeText([]))
print(countMatches([2, 3, 5, 7], 3...6), sum(5..<9), sum([20, 30, 40].dropFirst()))
if let letters = spread("swift") {
    print(letters.low, letters.high)
}
if let words = spread(["mid", "zebra", "ant"]) {
    print(words.low, words.high)
}
