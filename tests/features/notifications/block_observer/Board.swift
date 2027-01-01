import Foundation

final class Board: @unchecked Sendable {
    private let center: NotificationCenter
    private var tokens: [any NSObjectProtocol] = []
    private(set) var lines: [String] = []

    init(center: NotificationCenter) {
        self.center = center
    }

    func watch(_ station: Station?) {
        let arrived = center.addObserver(forName: .trainArrived, object: station, queue: nil) { [weak self] note in
            let number = note.userInfo?["number"] as? Int ?? -1
            let late = note.userInfo?["late"] as? Double ?? -1
            let place = note.userInfo?["station"] as? String ?? "nowhere"
            self?.lines.append("\(number) at \(place) late \(late)")
        }
        let left = center.addObserver(forName: .trainLeft, object: station, queue: nil) { [weak self] note in
            self?.lines.append("left \(note.userInfo == nil)")
        }
        tokens += [arrived, left]
    }

    func stop() {
        for token in tokens { center.removeObserver(token) }
        tokens.removeAll()
    }
}
