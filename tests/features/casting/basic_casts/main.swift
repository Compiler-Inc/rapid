let tune = Song(title: "tide", artist: "mona", seconds: 215)
let film = Movie(title: "dunes", rating: 7.25)
let list: [Media] = [tune, film, Media(title: "blank"), asMedia(tune)]
for media in list { print(detail(media)) }
print(countSongs(list), countSongs([]))
print(forcedLength(list[0]), forcedLength(asMedia(tune)))
print(list[1] is Movie, list[1] is Song, (list[2] as? Movie) == nil)
print(asMedia(tune) === tune)
