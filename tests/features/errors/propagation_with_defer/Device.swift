enum DeviceError: Error {
    case jammed(tray: Int8, sheets: Int)
    case noPaper
}

final class Printer {
    var log: [String] = []
    var isBusy = false

    func feed(_ sheet: Int) throws {
        log.append("feed \(sheet)")
        defer { log.append("fed \(sheet)") }
        if sheet == 3 { throw DeviceError.jammed(tray: -2, sheets: sheet) }
        if sheet > 40 { throw DeviceError.noPaper }
        log.append("ok \(sheet)")
    }

    func drain() -> String {
        defer { log.removeAll() }
        return log.joined(separator: ", ")
    }
}
