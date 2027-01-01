@MainActor final class Counter {
    private(set) var count = 0

    func start(_ steps: Int) -> Task<Void, Never> {
        Task {
            for step in 1...steps {
                count += step
                await Task.yield()
            }
        }
    }

    func half(_ number: Int) -> Task<Int, any Error> {
        Task(priority: .utility) {
            guard number.isMultiple(of: 2) else { throw CancellationError() }
            return number / 2
        }
    }
}
