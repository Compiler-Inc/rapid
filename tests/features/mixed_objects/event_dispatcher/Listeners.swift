class Listener {
    let label: String
    private(set) var seen: [String] = []

    init(label: String) {
        self.label = label
    }

    func receive(_ event: Dispatcher.Event) -> Bool {
        seen.append("\(event.name)@\(event.hops)")
        return true
    }

    func listen(to name: String, on dispatcher: Dispatcher) -> Int {
        return dispatcher.on(name) { [weak self] event in
            self?.receive(event) ?? false
        }
    }

    deinit {
        print("listener \(label) freed")
    }
}

final class NumberListener: Listener {
    var total = 0

    override func receive(_ event: Dispatcher.Event) -> Bool {
        guard let number = event.payload as? Int else { return false }
        total += number
        return super.receive(event)
    }
}
