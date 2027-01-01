let songs = [
    Song(rating: 3, id: 901, title: "harbour"),
    Song(rating: -1, id: -44, title: "a slow train through the valley"),
]
let rooms = [Room(floor: 2, door: "b"), Room(floor: 10, door: "a")]
print(ids(songs), ids(rooms))
print(find(-44, in: songs)?.title ?? "none", find(1, in: songs)?.title ?? "none")
print(find("10-a", in: rooms)?.floor ?? 0)
print(rate(songs, id: 901, as: 5).map { $0.rating })
let session = Session(seconds: 3.5)
let other = Session(seconds: 3.5)
withExtendedLifetime((session, other)) {
    print(sameSession(session, session), sameSession(session, other))
    print(find(other.id, in: [session, other]) === other)
}
