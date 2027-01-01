func go() async { let b = Bank(); print(await b.pay(3), await b.sum, await later(4)) }
func run() { print("sync") }
