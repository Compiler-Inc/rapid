import Foundation

class Plain: NSObject, PlayerDelegate {
    var log: [Int] = []
    func player(_ player: Player, didReach position: Int) { log.append(position) }
    func playerShouldStop(_ player: Player) -> Bool { log.count == 3 }
}

final class Titled: Plain {
    func title(for player: Player) -> String { "title \(player.count)" }
    var limit: Int { 12 }
}

final class Counter: NSObject, Counting {
    var count = 5
    func add(_ n: Int) { count += n }
}

func run() {
    let player = Player(), plain = Plain(), titled = Titled()
    print(player.play(2))
    player.delegate = plain
    print(player.play(9), plain.log)
    player.delegate = titled
    print(player.play(1), titled.log, limitOf(plain), limitOf(titled))
    let any: any PlayerDelegate = titled
    print(any.title?(for: player) ?? "no", (plain as any PlayerDelegate).title?(for: player) ?? "no", any.limit ?? 0)
    let all: [any Counting] = [player, Counter()]
    print(player.total(all), all.map { $0.count })
    print(player.delegate === titled, player.conforms(to: Counting.self))
}
