import Combine

final class Recorder {
    private(set) var events: [String] = []
    private var subscriptions = Set<AnyCancellable>()

    func follow(_ thermostat: Thermostat) {
        thermostat.target
            .sink { [unowned self] value in self.events.append("target \(value)") }
            .store(in: &subscriptions)
        thermostat.samples
            .filter { $0 != 0 }
            .map { $0 * 10 }
            .sink(
                receiveCompletion: { [unowned self] completion in
                    switch completion {
                    case .finished:
                        self.events.append("finished")
                    case .failure(.unplugged(let code)):
                        self.events.append("unplugged \(code)")
                    }
                },
                receiveValue: { [unowned self] value in self.events.append("sample \(value)") }
            )
            .store(in: &subscriptions)
    }

    func stop() {
        subscriptions.removeAll()
    }
}
