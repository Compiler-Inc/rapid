struct Mixer {
    @Bounded(low: -10, high: 10) var balance: Int = 3
    var label: String
    @Bounded(low: 5, high: 100) var volume: Int
    @Bounded(wrappedValue: 900, low: 20, high: 400) var tempo: Int
    @Bounded var pitch: Int

    init(label: String, pitch: Int, range: Int) {
        self.label = label
        self._pitch = Bounded(wrappedValue: pitch, low: -range, high: Int16(range))
    }

    mutating func nudge(by n: Int) {
        balance += n
        volume += n
        tempo += n
        pitch += n
    }
}

func levels(_ mixer: Mixer) -> [Int] {
    return [mixer.balance, mixer.volume, mixer.tempo, mixer.pitch]
}
