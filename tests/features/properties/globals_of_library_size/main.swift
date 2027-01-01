import Foundation

var top = Mark(name: "top", day: small, link: URL(string: "https://example.com/t"))
let topDay = Date(timeIntervalSince1970: 9)

func show(_ mark: Mark) {
    print(mark.name, mark.day.timeIntervalSince1970, mark.link?.absoluteString ?? "-", mark.count)
}

for mark in Mark.all { show(mark) }
print(Mark.nobody == nil, Mark.start.timeIntervalSince1970)
if case .page(let url, let seen) = source { print(url, seen.timeIntervalSince1970) }
show(left)
print(number, pair.0.timeIntervalSince1970, pair.1)
change(3)
show(changing)
if let latest { show(latest) }
print(readTopLevel(), readTopLevel())
top.count += 10
show(top)
