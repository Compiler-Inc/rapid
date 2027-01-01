var total = 0
var later: Int
var name: String
name = "a"
if name.isEmpty { later = 1 } else { later = 2 }
total = later
@MainActor func stop() -> Never { stop() }
if total > 100 { stop() }
stop()
let late = 5
var after: Int
after = 6
let g = { late }
