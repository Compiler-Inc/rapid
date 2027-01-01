let rec = BoxScope.Record(title: "alpha", count: 3)
let recCopy = try roundTripBox(rec)
print(recCopy == rec, recCopy.hashValue == rec.hashValue, recCopy.title)

let p1 = BoxScope.Payload.note("hi")
let p2 = try roundTripBox(p1)
print(p2 == p1, p2.hashValue == p1.hashValue)

print(BoxScope.Rank.low < BoxScope.Rank.high, BoxScope.Rank.allCases.count, BoxScope.Rank.low.hashValue == BoxScope.Rank.low.hashValue)
print(BoxScope.KeyName.first.stringValue, BoxScope.KeyName(stringValue: "second") == .second, BoxScope.KeyName.first.intValue == nil)

let extra = BoxScope.Extra(flag: true, tag: "z")
let extraCopy = try roundTripBox(extra)
print(extraCopy == extra, extraCopy.hashValue == extra.hashValue)
