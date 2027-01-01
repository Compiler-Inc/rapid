let count = 3
var total = 0
func twice(_ n: Int) -> Int { n + n }
total = twice(count)
struct Oops: Error {}
func risky() throws { throw Oops() }
try risky()
