import Combine

enum ProbeError: Error {
    case unplugged(Int)
}

final class Thermostat {
    let target = CurrentValueSubject<Double, Never>(19.5)
    let samples = PassthroughSubject<Int, ProbeError>()

    func raise(by amount: Double) {
        target.value += amount
    }

    func record(_ values: [Int]) {
        for value in values { samples.send(value) }
    }

    func unplug(code: Int) {
        samples.send(completion: .failure(.unplugged(code)))
    }
}
