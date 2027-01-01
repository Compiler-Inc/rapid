enum Source {
    case local(String)
    case remote(String)
    case missing
}

enum Signal {
    case on(Bool)
    case off(Bool)
    case idle
}

enum Amount {
    case coins(Int)
    case notes(Int)
}
