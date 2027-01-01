for page in [0, 7, 104, 403, 404, 503, 601] {
    print(page, handle(page))
}
for page in [0, 503, 502, 100, 12] {
    do {
        print(page, try onlyOffline(page))
    } catch let failure as FormatFailure {
        print(page, "format", failure.line)
    } catch {
        print(page, "passed on \(error)")
    }
}
