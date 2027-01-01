import Foundation

private final class Reader {
    struct EOF {
        let mark: Int
    }

    func finish() -> Int {
        let value = EOF(mark: 42)
        return value.mark
    }
}

print(Reader().finish())
