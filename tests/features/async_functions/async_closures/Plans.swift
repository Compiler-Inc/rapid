func adder(_ n: Int) -> Step {
    return { value in
        await Task.yield()
        return value + n
    }
}

func triple(_ value: Int) async -> Int {
    return value * 3
}

func runPlan(from start: Int) async -> Int {
    let plan = chain([adder(4), triple, { $0 - 100 }])
    return await plan(start)
}

func open(door: String, worksOn: Int) async -> String {
    return await retry(4) { attempt in
        await Task.yield()
        if attempt < worksOn { throw AttemptError(attempt: attempt) }
        return "\(door) opened on \(attempt)"
    }
}
