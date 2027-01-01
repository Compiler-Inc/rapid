enum Refusal: Error {
    case tooMany(Int)
}

struct Report: Error {
    var lines = ["first", "second"]
    var code = 40
    var weight = 2.5
}

func attempt<Failure: Error, Value>(_ work: () throws(Failure) -> Value) -> Result<Value, Failure> {
    do {
        return .success(try work())
    } catch {
        return .failure(error)
    }
}

func passOn<Failure: Error, Value>(_ work: () throws(Failure) -> Value) throws(Failure) -> Value {
    do {
        return try work()
    } catch {
        print("passed on")
        throw error
    }
}
