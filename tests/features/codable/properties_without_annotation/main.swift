import Foundation

var retry = Retry()
retry.level = .low
retry.limits.most = 9
let data = try JSONEncoder().encode(retry)
let again = try JSONDecoder().decode(Retry.self, from: data)
print(again.next == .distantPast, again.level, again.id == retry.id, again.limits, again.ratio, again.host.identifier, again.fixed)
do {
    _ = try JSONDecoder().decode(Retry.self, from: Data("{\"next\": 1, \"level\": \"none\"}".utf8))
} catch { print("no such level") }
