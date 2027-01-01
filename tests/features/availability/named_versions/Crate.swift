// Versions that an option of the compiler gives a name to.
@available(Kit, *)
struct Crate {
    var weight: Int
    @available(Kit_Next, *)
    func doubled() -> Int { weight * 2 }
}

@available(Far, *)
func fromFar() -> String { "far" }

func reach() -> String {
    if #available(Far, *) { return fromFar() }
    return "near"
}

func next(_ crate: Crate) -> Int {
    guard #available(Kit_Next, *) else { return -1 }
    return crate.doubled()
}

func isOld() -> Bool {
    if #unavailable(Far) { return true }
    return false
}
