final class Listener: PlayerDelegate {
    let tag: Int
    let limit: Double
    private(set) var seen: [Double] = []

    init(tag: Int, limit: Double) {
        self.tag = tag
        self.limit = limit
    }

    func player(_ player: Player, didReach position: Double) -> Bool {
        seen.append(position)
        return position < limit
    }
}

@MainActor
final class Transcript {
    var lines: [String] = []
}

@MainActor
func session(limit: Double) async -> [String] {
    let listener = Listener(tag: 64, limit: limit)
    let player = Player()
    let transcript = Transcript()
    player.delegate = listener
    player.onStop = { transcript.lines.append($0) }
    await player.play(steps: [1.5, 2, 4.25])
    transcript.lines.append("\(listener.seen)")
    player.delegate = nil
    await player.play(steps: [-10])
    return transcript.lines
}
