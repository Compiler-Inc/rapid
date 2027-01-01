import Foundation

let one = Failure(code: 1), two = Failure(code: 2, retry: true)
print(Loadable<Int>.failed(one) == .failed(one), Loadable<Int>.failed(one) == .failed(two), Loadable.loaded(3) == .loaded(3))
let report = Report(last: nil, all: [one, two], byName: ["x": two], rank: .high)
let other = Report(last: one, all: [one, two], byName: ["x": two], rank: .high)
print(report == other, report == report, Set([report, other, report]).count)
let coder = JSONEncoder()
coder.outputFormatting = .sortedKeys
print(String(decoding: try coder.encode(other), as: UTF8.self))
print(String(decoding: try coder.encode(report), as: UTF8.self))
print(try JSONDecoder().decode(Report.self, from: coder.encode(report)) == report)
print(Place(rank: 1.5).rank)
