let printer = Printer()
for pages in [[1, 2], [2, 3, 4], [5, 41, 6], []] {
    do {
        print(try runJob(printer, name: "j\(pages.count)", pages))
    } catch {
        print("escaped \(error)")
    }
    print(printer.drain())
}
print(printer.isBusy, printer.log.isEmpty)
