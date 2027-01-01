@MainActor final class Session {
    var marks = 0
    let fixed = 10
    func mark() -> Int { marks += 1; return marks }
}

actor Counter {
    var total = 0
    let limit = 5
    func add(_ by: Int) -> Int { total += by; return total }

    func inside() async -> Int {
        async let a = add(1)
        async let b = limit
        let first = await a
        async let c = total
        return await first + b + c
    }

    func other(_ counter: Counter) async -> Int {
        async let a = counter.add(3)
        return await a
    }
}

struct Refused: Error { let number: Int }

func checked(_ number: Int) async throws -> Int {
    if number < 0 { throw Refused(number: number) }
    return number
}

func double(_ number: Int) async -> Int { number * 2 }
