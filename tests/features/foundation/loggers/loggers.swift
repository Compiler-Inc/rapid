import os

public enum Journal {
    public static let home = "org.example.journal"

    public static let main = Logger(subsystem: home, category: "main")
    public static let disk = Logger(subsystem: home, category: "disk")
}

public func note(_ count: Int, _ name: String) -> Int {
    Journal.main.error("Lost: \(name, privacy: .public)")
    Journal.disk.fault("Disk: \(count - 1) of \(count) gone")
    Journal.disk.debug("plain")
    return Journal.home.count
}
