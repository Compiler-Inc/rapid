enum Signal {
    case red
    case amber
    case flashing(times: Int)
    case custom(String, Bool)
}

func signals() -> [Signal] {
    return [.red, .amber, .flashing(times: -4), .custom("blue", true)]
}
