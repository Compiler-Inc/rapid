func through<S: Source>(_ source: S) throws(S.Failure) -> S.Output { try source.pull() }

func caught<S: Source>(_ source: S) -> String {
    do {
        let first = try source.pull()
        let second = try through(source)
        return "\(first) \(second)"
    } catch {
        return "caught \(error)"
    }
}

func pattern<S: Source>(_ source: S) -> String {
    do {
        return "\(try source.pull())"
    } catch let bad as Bad where bad.n > 5 {
        return "far too much, \(bad.why)"
    } catch is Bad {
        return "bad"
    } catch {
        return "other \(type(of: error))"
    }
}

func again<S: Source>(_ source: S, _ log: inout [String]) throws(S.Failure) -> S.Output {
    for step in 0..<2 {
        do {
            return try source.pull()
        } catch {
            log.append("step \(step): \(error)")
        }
    }
    return try source.pull()
}

struct Holder<E: Error> {
    let body: (Int) throws(E) -> Int
    func run(_ n: Int) throws(E) -> Int { try body(n) }
}
func half(_ n: Int) throws -> Int {
    if n % 2 == 1 { throw Bad(n: n, why: "odd") }
    return n / 2
}
func held(_ n: Int) -> String {
    let holder = Holder<any Error>(body: half)
    do { return "\(try holder.run(n))" } catch { return "held \(error)" }
}
