import Combine

final class Signals {
    let taps = PassthroughSubject<Void, Never>()
    private(set) var log: [String] = []
    private var bag = Set<AnyCancellable>()

    init() {
        taps.sink { self.log.append("tap") }.store(in: &bag)
        taps.map { "mapped" }.sink { self.log.append($0) }.store(in: &bag)
        taps.scan(0) { count, _ in count + 1 }.sink { self.log.append("count \($0)") }.store(in: &bag)
    }

    func stop() { bag.removeAll() }
}
