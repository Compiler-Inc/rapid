import Combine

final class Dial: Model, Plain {
    @Published var angle: Double = 0
    var title: String { "dial \(angle)" }
    func handle(_ input: Double) { angle += input }
    func reset() { angle = 0 }
}
