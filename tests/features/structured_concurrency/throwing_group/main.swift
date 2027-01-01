let good = [
    Parcel(id: 30, text: "2.5", limit: 9),
    Parcel(id: -4, text: "8", limit: 8),
    Parcel(id: 12, text: "0.75", limit: 1),
]
print(await report(good))
print(await report(good + [Parcel(id: 77, text: "10.5", limit: 6)]))
print(await report([Parcel(id: 5, text: "heavy", limit: 3)] + good))
print(await report([]))
