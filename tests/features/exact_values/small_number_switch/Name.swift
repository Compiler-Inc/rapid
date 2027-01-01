func name(_ n: Int8) -> String {
    switch n {
    case -1: return "minus one"
    case 0: return "zero"
    case 127: return "top"
    default: return "other"
    }
}

func size(_ n: UInt8) -> Int {
    switch n {
    case 0: return 0
    case 255: return 2
    default: return 1
    }
}
