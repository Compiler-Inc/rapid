/* Values written without `await` or `try`. */
@MainActor func onMain(_ session: Session) async -> [Int] {
    async let a = session.mark()
    let first = await a
    async let b = session.marks
    async let c = session.fixed
    async let d = double(session.marks)
    return await [first, b, c, d]
}

func outside(_ session: Session, _ counter: Counter) async throws -> [Int] {
    async let a = session.mark()
    let first = await a
    async let b = counter.add(2)
    let second = await b
    async let c = checked(second)
    async let d = double(counter.add(1))
    return try await [first, second, c, d]
}

func fails() async -> String {
    async let good = checked(1)
    async let bad = checked(-4)
    do {
        let sum = try await good + bad
        return "sum \(sum)"
    } catch let error as Refused {
        return "refused \(error.number)"
    } catch {
        return "other"
    }
}

@MainActor func closures(_ session: Session) async -> Int {
    async let a = [1, 2, 3].map { $0 + 1 }.count
    async let b = double(session.fixed)
    return await a + b
}
