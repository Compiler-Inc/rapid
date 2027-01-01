func printPages(_ printer: Printer, _ pages: [Int]) throws -> Int {
    printer.isBusy = true
    defer {
        printer.isBusy = false
        printer.log.append("idle")
    }
    var done = 0
    for page in pages {
        try printer.feed(page)
        done += 1
    }
    return done
}

func runJob(_ printer: Printer, name: String, _ pages: [Int]) throws -> String {
    defer { printer.log.append("job \(name) closed") }
    do {
        let count = try printPages(printer, pages)
        return "\(name) printed \(count)"
    } catch DeviceError.jammed(let tray, let sheets) {
        printer.log.append("jam handled")
        return "\(name) jammed \(tray) \(sheets) busy \(printer.isBusy)"
    }
}
