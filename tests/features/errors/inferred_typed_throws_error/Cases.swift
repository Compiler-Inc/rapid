enum Step {
    case next
    case stop
}

struct SampleFault: Swift.Error {
    let code: Int
}

struct Stream<Element> {
    let iterate: ((Element) -> Step) -> Void

    func walk<Failure>(_ body: (Element) throws(Failure) -> Step) throws(Failure) {
        var caught: Failure? = nil
        self.iterate { value in
            do {
                return try body(value)
            } catch let error as Failure {
                caught = error
                return .stop
            } catch {
                preconditionFailure("unexpected error")
            }
        }
        if let caught {
            throw caught
        }
    }

    func walkShadowed<Error>(_ body: (Element) throws(Error) -> Step) throws(Error) {
        var caught: Error? = nil
        self.iterate { value in
            do {
                return try body(value)
            } catch let error as Error {
                caught = error
                return .stop
            } catch {
                preconditionFailure("unexpected error")
            }
        }
        if let caught {
            throw caught
        }
    }
}

func checkInferredThrows() -> String {
    let items = [1, 2, 3, 4]
    let stream = Stream<Int> { body in
        for item in items {
            if case .stop = body(item) { break }
        }
    }
    var sum = 0
    do {
        try stream.walk { value throws(SampleFault) in
            sum += value
            return value == 2 ? .stop : .next
        }
    } catch {
        return "bad1:\(error.code)"
    }
    var seen = 0
    var caughtCode = -1
    do {
        try stream.walkShadowed { value throws(SampleFault) in
            seen += value
            if value == 3 { throw SampleFault(code: 17) }
            return .next
        }
    } catch {
        caughtCode = error.code
    }
    return "\(sum),\(seen),\(caughtCode)"
}
