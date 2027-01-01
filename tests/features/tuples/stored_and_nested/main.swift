var track = makeTrack()
print(best(track) == nil)
track.mark("first", 40)
track.mark("the second mark on the track", -7)
track.mark("third", 1_000_000)
track.move((0.25, 100))
print(track.position.x, track.position.y)
if let top = best(track) {
    print(top.name, top.score)
}
print(total(track), track.marks[1].name)
delay(&track, hours: -300)
print(track.span.start, track.span.end.hour, track.span.end.late)
let copy = track
track.marks[0].score = 5
print(total(track), total(copy))
