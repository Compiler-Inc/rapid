struct R { func brace() -> Int { let a = 4, b = 2; return a / b / 1 }
    func m(_ s: String) -> Bool { s.contains(/[{"]+\/x/) }
    let s = #"a " { \#("}" + "{") "# }
print(R().brace(), R().m("x"), R().s)
