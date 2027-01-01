func pullInt(_ source: some Source<Int, Dry>, _ step: Int) -> String {
    do {
        return "\(try source.pull(step))"
    } catch {
        switch error {
        case .dry(let depth): return "dry at \(depth)"
        case .sealed: return "sealed"
        }
    }
}

func pullAny<T>(_ source: any Source<T, Never>) -> T { source.pull(1) }

func makeWell(_ depth: Int) -> some Source<Int, Dry> { Well(depth: depth) }

func pullAll(_ sources: [any Source<Int, Dry>]) -> [String] { sources.map { pullInt($0, 3) } }

func folded<S: Source>(_ source: S) throws(S.Failure) -> [S.Output] {
    try source.fold([]) { $0 + [$1] }
}

func reported<S: Source>(_ source: S, _ step: Int) -> String where S.Failure == Report, S.Output == String {
    do {
        return try source.pull(step)
    } catch {
        return "\(error.place) \(error.depth) \(error.tries)"
    }
}

func fetchTwice<F: Fetcher>(_ fetcher: F, _ id: Int) async throws(F.Failure) -> [F.Value] {
    let first = try await fetcher.fetch(id)
    return [first, try await fetcher.fetch(id)]
}
