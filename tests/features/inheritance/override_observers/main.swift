print(adjust(Dial()))
let watched = WatchedDial()
print(adjust(watched))
watched.level *= 2
watched.name = "knob"
print(watched.history, watched.level, watched.name)
