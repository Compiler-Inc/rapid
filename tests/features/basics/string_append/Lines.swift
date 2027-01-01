func ladder(_ n: Int) -> String {
    var text = ""
    var i = 0
    while i < n {
        text += "\(i)-"
        i += 1
    }
    return text
}
