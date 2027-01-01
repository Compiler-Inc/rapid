func f() throws { throw Failure(code: 7) }
func run() { do { try f() } catch { print(error) } }
