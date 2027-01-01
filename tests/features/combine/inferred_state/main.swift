import Combine

let player = Player()
var changes = 0
let watch = player.objectWillChange.sink { _ in changes += 1 }
let names = player.$name.sink { print("name", $0) }
player.volume += 3
player.toggle()
player.name = "song"
watch.cancel()
player.volume = 0
print(changes, player.volume, player.isPlaying, player.name, cells())
