import Combine

enum Missing: Error { case empty }

func result<T: Decodable>() -> AnyPublisher<T, Missing> {
    Fail<T, Missing>(error: .empty).eraseToAnyPublisher()
}

func lookup() -> AnyPublisher<[String: Int], Never>? {
    result().replaceError(with: [:]).eraseToAnyPublisher()
}

let subscription = lookup()?.sink { print($0.count) }
