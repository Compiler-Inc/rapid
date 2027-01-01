final class W: Watcher { var count = 0; func saw(_ n: Int) { count += n } }
func run() { let w: any Watcher = W(); w.seen(3); w.count += 1; print(w.count) }
