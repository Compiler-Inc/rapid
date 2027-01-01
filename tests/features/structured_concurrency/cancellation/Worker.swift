struct Outcome {
    var id: Int
    var finished: Bool
    var reason: String
}

func spinUntilCancelled(id: Int) async -> Outcome {
    while !Task.isCancelled {
        await Task.yield()
    }
    return Outcome(id: id, finished: false, reason: "saw flag")
}

func checkEveryStep(id: Int) async -> Outcome {
    do {
        while true {
            try Task.checkCancellation()
            await Task.yield()
        }
    } catch is CancellationError {
        return Outcome(id: id, finished: false, reason: "threw")
    } catch {
        return Outcome(id: id, finished: false, reason: "unexpected")
    }
}

func quick(id: Int) async -> Outcome {
    return Outcome(id: id, finished: true, reason: "done")
}
