struct Ctx {}
infix operator >>>

func >>> <T>(left: T, right: Ctx) -> String { "plain" }
func >>> <T>(left: T?, right: Ctx) -> String { "opt" }

func check<T>(_ x: T?) -> String {
    return x >>> Ctx()
}

func optBool(_ b: Bool?) -> Bool? { return b ?? false }
func optStr(_ s: String?) -> String { return s ?? "empty" }

print(check(Optional(1)))
print(optBool(nil) == false)
print(optStr(nil))
