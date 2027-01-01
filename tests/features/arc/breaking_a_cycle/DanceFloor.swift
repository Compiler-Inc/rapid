final class DanceFloor {
    var lead: Dancer?
    let songs: Int

    init(songs: Int) {
        self.songs = songs
    }

    func pair(_ left: String, _ right: String) {
        let first = Dancer(name: left)
        let second = Dancer(name: right)
        first.partner = second
        second.partner = first
        let songs = self.songs
        first.onFinish = {
            print("\(first.name) finished \(songs) songs with \(second.name)")
        }
        lead = first
    }

    func names() -> String {
        guard let lead else { return "empty" }
        return "\(lead.name) \(lead.partner?.name ?? "alone") \(lead.partner?.partner === lead)"
    }

    func close() {
        lead?.finish()
        print("cycle broken")
        lead = nil
    }
}
