import Combine

final class Player: ObservableObject {
    @Published var volume: Int = 40
    @Published private(set) var title: String
    @Published var position: Double?
    var plays: Int8 = 0

    init(title: String) {
        self.title = title
    }

    func play(_ next: String) {
        title = next
        position = 0.5
        plays += 1
    }
}
