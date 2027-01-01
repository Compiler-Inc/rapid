func words(_ n: Int) -> [String] {
    var list = ["zero"]
    list.append("one")
    if n > 1 {
        list.append("a word that is longer than the others")
    }
    return list
}
