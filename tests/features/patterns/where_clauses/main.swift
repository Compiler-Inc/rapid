let parcels = [
    Parcel(grams: 0, express: false, zone: 1, note: nil),
    Parcel(grams: 200, express: false, zone: 1, note: "fragile"),
    Parcel(grams: 200, express: true, zone: 1, note: "gift"),
    Parcel(grams: 900, express: false, zone: 5, note: "return"),
    Parcel(grams: 901, express: false, zone: -2, note: nil),
    Parcel(grams: 500, express: false, zone: 3, note: "leave it with the neighbours"),
    Parcel(grams: 499, express: false, zone: 3, note: "bell"),
]
for parcel in parcels {
    print(cost(parcel), route(parcel))
}
print(totalCost(parcels))
print(line(4, 4), line(-6, 6), line(101, 3), line(2, 101), line(0, 0), separator: ", ")
