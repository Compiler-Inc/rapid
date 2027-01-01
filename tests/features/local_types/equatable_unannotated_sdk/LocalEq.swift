import Foundation

func runLocalEquatableUnannotated() -> [Bool] {
    struct LocalToken: Error, Equatable {
        private let identifier = UUID()
    }
    let a = LocalToken()
    let b = LocalToken()
    return [a == a, a == b]
}
