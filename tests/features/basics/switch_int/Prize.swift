func prize(_ place: Int) -> Int {
    switch place {
    case 1: return 500
    case 2, 3: return 120
    default: return -1
    }
}
