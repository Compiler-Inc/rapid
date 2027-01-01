import Combine
import Foundation

var hub: Hub? = Hub(limit: 50)
let attic = Probe(name: "attic", offset: 0.5)
let cellar = Probe(name: "cellar", offset: -2)
var alarms: [String] = []
let subscription = hub!.alarms.sink { alarms.append($0) }
print(try hub!.export())
attic.feed([99])
hub!.attach(attic)
hub!.attach(cellar)
attic.feed([20, 61.25, nil])
cellar.feed([nil, 52])
print(alarms, hub!.snapshot.silent)
hub!.calibrate(by: 10)
cellar.feed([52])
print(try hub!.export())
let text = try hub!.export()
let copy = try JSONDecoder().decode(Snapshot.self, from: Data(text.utf8))
print(copy == hub!.snapshot, copy.latest.count, attic.offset, cellar.offset)
subscription.cancel()
hub = nil
print(attic.delegate == nil, alarms.count)
