func f() throws { throw Failure(code: 7) }
func run() { do { try f() } catch let e as Failure { print(e.code) } catch { print("other") } }
