import Foundation

final class OtherErrors {
    enum Error: Swift.Error {
        case other
    }
}

final class Runner: NSObject {
    func run() {
        enum LocalError: Error {
            case first
            case second
        }
        let values: Set<LocalError> = [.first, .second, .first]
        print(LocalError.first == .first, LocalError.first == .second, values.count)
    }
}

Runner().run()
