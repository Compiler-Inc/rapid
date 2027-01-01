let library: [Media] = [
    Song(title: "Rain", seconds: 215),
    Song(title: "Night", seconds: 1200),
    Film(title: "Harbour", rating: 7.5),
    ShortFilm(title: "Kite", rating: 8.25),
    Media(title: "Leaflet"),
]
for item in library {
    print(describe(item))
}
print(totalSeconds(library))
let values: [Any] = [0, -5, 31, 2.75, "text", (3, 4), [1, 2, 3], library[0], true, Int8(4)]
for value in values {
    print(identify(value))
}
