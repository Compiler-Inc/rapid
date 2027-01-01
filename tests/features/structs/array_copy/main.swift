var original = Playlist(title: "morning", tracks: [], lengths: [])
original.add("intro", length: 30)
original.add("a slow song with quite a long name", length: 412)
var shared = original
shared.lengths[1] = 7
let mixed = remix(original)
print(original.title, original.tracks, original.lengths, original.total)
print(shared.title, shared.tracks, shared.lengths, shared.total)
print(mixed.title, mixed.tracks, mixed.lengths, mixed.total)
print(trim(&shared))
print(shared.tracks, original.tracks)
let lists = [original, shared, mixed]
print(lists[0].total, lists[1].total, lists[2].total)
