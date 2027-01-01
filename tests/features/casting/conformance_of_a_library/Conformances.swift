import ObjectiveC

// No symbol of the library that has these conformances is used, only the runtime looks for them.
func conformancesOfALibrary() -> [Bool] {
    let object: Any.Type = NSObject.self
    return [object is any Hashable.Type, object is any CVarArg.Type, object is any Error.Type]
}
