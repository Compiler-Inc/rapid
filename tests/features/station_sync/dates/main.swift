import Foundation

let calendar = Day.utc
let first = Day(year: 2024, month: 2, number: 27)
print(first.text, Day(text: "2024/3/1")?.text ?? "none", Day(text: "2024/3") == nil)
let start = first.start(in: calendar)!
let days = Day.between(start, start.addingTimeInterval(4 * 86_400), in: calendar)
print(days.map(\.text))
print(first < days[1], days.sorted(by: >).first!.text)
var some = Set(days)
some.remove(days[2])
print(Day.groups(of: some, limit: 2, in: calendar).map { $0.map(\.text) })
print(Day.seconds(days.reversed(), in: calendar), Day.seconds([], in: calendar))
print(try JSONDecoder().decode(Day.self, from: JSONEncoder().encode(first)) == first)
