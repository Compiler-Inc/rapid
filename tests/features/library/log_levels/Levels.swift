import OSLog

let log = Logger(subsystem: "tests.log-levels", category: "one")
enum Weight { case light, heavy }

func level(_ n: Int) -> OSLogType {
    log.error("asked for \(n)")
    return .error
}

/* The level and the logger depend on something, the text does not. A message in an argument is a message of its own. */
func write(_ n: Int, _ weight: Weight, _ given: OSLogType?) {
    log.log(level: n > 1 ? .error : .default, "\(n, privacy: .public)%")
    log.log(level: given ?? .fault, "given \(n)")
    let chosen: OSLogType = switch weight { case .light: .error; case .heavy: .fault }
    log.log(level: chosen, "chosen \(n)")
    (n > 1 ? log : Logger(subsystem: "tests.log-levels", category: "two")).error("which \(n)")
    log.log(level: { log.error("inside"); return .fault }(), "outside \(n)")
    log.log(level: level(n), "last")
}
