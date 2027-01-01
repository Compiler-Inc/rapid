@rethrows @usableFromInline
protocol _ErrorMechanism {
    associatedtype Output
    func get() throws -> Output
}

extension Result: _ErrorMechanism {}

func unwrap<M: _ErrorMechanism>(_ m: M) -> M.Output? {
    return try? m.get()
}

let r: Result<Int, Error> = .success(42)
print(unwrap(r) ?? -1)
