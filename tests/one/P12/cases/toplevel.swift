var total: Int = 1
@MainActor func bump() { total = 2 }
bump()
var later: Int?
total = 3
