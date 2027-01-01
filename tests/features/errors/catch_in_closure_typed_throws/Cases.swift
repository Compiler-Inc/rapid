struct FaultA: Error {
    let code: Int
}

struct FaultB: Error {}

func runInt(_ body: () -> Int) -> Int {
    body()
}

func tagValue<T>(_ value: T) -> Int {
    if let a = value as? FaultA { return a.code }
    return -1
}

func callInsideClosure<E: Error>(_ fn: () throws(E) -> Int) throws(E) -> Int {
    var saved: E? = nil
    let result = runInt {
        do {
            return try fn()
        } catch let e as E {
            saved = e
            return 0
        } catch {
            return tagValue(error)
        }
    }
    if let saved { throw saved }
    return result
}

func concreteInsideClosure(_ fn: () throws(FaultA) -> Int) -> Int {
    runInt {
        do {
            return try fn()
        } catch {
            return tagValue(error)
        }
    }
}

func concreteOutsideClosure(_ fn: () throws(FaultA) -> Int) -> Int {
    do {
        return try fn()
    } catch {
        let exact: FaultA = error
        return exact.code
    }
}

func checkClosureCatch() -> String {
    var parts: [Int] = []
    do {
        parts.append(try callInsideClosure { () throws(FaultA) -> Int in 7 })
    } catch {
        parts.append(-9)
    }
    do {
        _ = try callInsideClosure { () throws(FaultA) -> Int in throw FaultA(code: 42) }
    } catch {
        parts.append(error.code)
    }
    parts.append(concreteInsideClosure { () throws(FaultA) -> Int in throw FaultA(code: 5) })
    parts.append(concreteOutsideClosure { () throws(FaultA) -> Int in throw FaultA(code: 9) })
    return parts.map(String.init).joined(separator: ",")
}
