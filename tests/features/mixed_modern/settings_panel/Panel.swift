@MainActor
final class Panel {
    @Ranged(0...100) var volume: Int = 40
    @Ranged(0.5...2.0) var speed: Double = 9
    var toggles: Toggles = []
    var title = "panel"
    private(set) var changes: [String] = []

    func update<Value: Equatable>(_ path: ReferenceWritableKeyPath<Panel, Value>, to value: Value, note: String) {
        guard self[keyPath: path] != value else { return }
        self[keyPath: path] = value
        changes.append(note)
    }

    var summary: String {
        let marks = "\($volume) \($speed)"
        let sound = toggles.contains(.muted) ? "muted" : "\(volume)"
        return "\(title) \(sound) \(speed) \(marks) \(toggles.rawValue)"
    }
}

func applyDefaults(to panel: Panel) async -> Int {
    await MainActor.run {
        panel.update(\.volume, to: 250, note: "volume")
        panel.update(\.speed, to: 2, note: "speed")
        panel.toggles.insert(.looping)
    }
    return await panel.changes.count
}
