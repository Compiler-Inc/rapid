import Combine

final class Player: ObservableObject {
    @Published var volume = 5
    @Published private(set) var isPlaying = false
    @Published var name = "none"

    func toggle() { isPlaying.toggle() }
}
