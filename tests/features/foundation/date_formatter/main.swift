import Foundation

let day = Stamp(format: "EEE, d MMM yyyy")
let time = Stamp(format: "h:mm a")
let sortable = Stamp(format: "yyyy-MM-dd HH:mm:ss")
let event = EventLine(title: "launch", date: Date(timeIntervalSince1970: 1_700_000_000))
print(render(event, day: day, time: time))
print(sortable.text(event.date), Stamp(format: "yyyy-MM-dd HH:mm", offsetHours: 9).text(event.date))
if let read = parseLine("1999-12-31 23:59:30|party", with: sortable) {
    print(read.title, read.date.timeIntervalSince1970, render(read, day: day, time: time))
}
print(parseLine("yesterday|party", with: sortable) == nil, parseLine("no bar", with: sortable) == nil)
