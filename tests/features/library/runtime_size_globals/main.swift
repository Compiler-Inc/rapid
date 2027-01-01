import Foundation

func seconds(_ day: Date) -> Int { Int(day.timeIntervalSince1970) }

var now = Date(timeIntervalSince1970: 500)
let fixed: Date? = Date(timeIntervalSince1970: 40)
var links: (URL?, URL) = (nil, URL(string: "https://example.org/a")!)

print(seconds(last), seconds(later(5)), seconds(last))
move(&last, by: 100)
move(&now, by: 1)
move(&visit.day, by: 10)
print(seconds(last), seconds(now), seconds(visit.day), seconds(fixed!))
print(home?.lastPathComponent ?? "none", visit.link == home, visit.name, visit.number)
visit = Visit(name: "third", day: now, link: nil, number: 9)
print(visit.name, visit.link == nil, seconds(visit.day), visit.number)

print(token == nil)
token = UUID(uuidString: "E621E1F8-C36C-495A-93FC-0C247A3E6E5F")
print(token!.uuidString)
print(seconds(bounds.from), seconds(bounds.to), days.map(seconds))
for one in Settings.visits { print(one.name, seconds(one.day), one.link?.path ?? "-", one.number) }
Settings.visits[1].day += 3
print(seconds(Settings.visits[1].day), seconds(Settings.start), Settings.place.path)
Settings.place.appendPathComponent("door")
print(Settings.place.lastPathComponent)

print(Counter.opened == nil, Counter.range.contains(Date(timeIntervalSince1970: 4)))
Counter.opened = now
Counter.range = now...now.addingTimeInterval(1)
print(seconds(Counter.opened!), Counter.range.contains(Date(timeIntervalSince1970: 4)))
links.0 = links.1.appendingPathComponent("b")
print(links.0!.path, links.1.path)

let read = { seconds(now) + seconds(last) }
now = Date(timeIntervalSince1970: 1)
print(read())
