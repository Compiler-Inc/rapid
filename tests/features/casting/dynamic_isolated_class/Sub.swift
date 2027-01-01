@MainActor protocol MP { func go() -> Int }; @MainActor final class M: MP { var a = 1; func go() -> Int { a } }
func f(_ x: Any) -> Bool { x is any MP }
@MainActor func mk() -> Any { M() }
