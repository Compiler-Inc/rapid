import Combine

final class PlayerLog {
    private(set) var changes = 0
    private(set) var lines: [String] = []
    private var subscriptions: [AnyCancellable] = []

    init(player: Player) {
        subscriptions.append(player.objectWillChange.sink { [weak self] in
            self?.changes += 1
        })
        subscriptions.append(player.$volume.dropFirst().removeDuplicates().sink { [weak self, unowned player] volume in
            self?.lines.append("volume \(player.volume) to \(volume)")
        })
        subscriptions.append(player.$title.combineLatest(player.$position).sink { [weak self] title, position in
            self?.lines.append("\(title) \(position ?? -1)")
        })
    }

    func cancelFirst() {
        subscriptions.removeFirst().cancel()
    }
}
