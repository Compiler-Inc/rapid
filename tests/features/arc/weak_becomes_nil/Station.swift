final class Station {
    let name: String
    var volume: Double = 6.5

    init(name: String) {
        self.name = name
    }

    deinit {
        print("station \(name) off")
    }
}

final class Radio {
    let id: Int
    weak var station: Station?
    var plays = 0

    init(id: Int) {
        self.id = id
    }

    func play() -> String {
        guard let station else { return "\(id) silence \(plays)" }
        plays += 1
        return "\(id) plays \(station.name) at \(station.volume)"
    }
}
