enum SampleFailure: Error {
    case boom
}

func runSync<T, E>(_ body: (@escaping (Result<T, E>) -> Void) -> Void) throws -> T {
    var out: Result<T, E>!
    body { out = $0 }
    return try out.get()
}

func runSync<T>(_ body: (@escaping (T) -> Void) -> Void) -> T {
    var out: T!
    body { out = $0 }
    return out
}

func produce(_ text: String, fail: Bool, _ completion: @escaping (Result<String, Error>) -> Void) {
    if fail {
        completion(.failure(SampleFailure.boom))
    } else {
        completion(.success(text))
    }
}

func run() {
    do {
        let ok = try runSync { produce("hello", fail: false, $0) }
        print(ok)
    } catch {
        print("unexpected")
    }
    do {
        let _ = try runSync { produce("nope", fail: true, $0) }
        print("unexpected")
    } catch {
        print("caught")
    }
}
