func f() throws { throw Trouble.code(3) }
func run() { do { try f() } catch Trouble.code(let n) { print(n) } catch { print("other") } }
