import Combine

let player = Player(title: "intro")
let log = PlayerLog(player: player)
player.volume = 55
player.volume = 55
player.volume = -3
player.play("verse")
player.plays = 100
print(log.lines)
print(log.changes, player.volume, player.title, player.position ?? 0, player.plays)
log.cancelFirst()
player.play("chorus")
print(log.changes, log.lines.count, log.lines.last ?? "none", player.plays)
