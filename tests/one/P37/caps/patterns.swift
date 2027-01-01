func word(_ n: Int) -> Int {
    switch n {
    case 0: return 10
    case 1...9: return 20
    default: return 30
    }
}
