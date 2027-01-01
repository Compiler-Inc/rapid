enum Outcome {
    case ok
    case failed(String)
    case pair(String, Int)
    case named(code: Int)
}

func describe(_ o: Outcome) -> String {
    switch o {
    case .ok:
        return "ok"
    case .failed(reason: let r):
        return "failed:" + r
    case .pair(_: let s, _: let n):
        return "pair:" + s + ":" + String(n)
    case .named(code: let c):
        return "named:" + String(c)
    }
}
