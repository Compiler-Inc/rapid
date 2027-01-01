@MainActor
protocol PlayerDelegate: AnyObject {
    var tag: Int { get }
    func player(_ player: Player, didReach position: Double) -> Bool
}

@MainActor
final class Player {
    weak var delegate: (any PlayerDelegate)?
    var onStop: (@MainActor (String) -> Void)?
    private var position = 0.0

    func play(steps: [Double]) async {
        for step in steps {
            await Task.yield()
            position += step
            if let delegate, !delegate.player(self, didReach: position) {
                onStop?("stopped by \(delegate.tag)")
                return
            }
        }
        onStop?("finished at \(position)")
    }
}
