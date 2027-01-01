func use(_ token: Token?) -> Int {
    if let token {
        return token.id
    }
    return -1
}
