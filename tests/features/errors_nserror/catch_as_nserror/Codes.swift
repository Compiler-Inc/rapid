import Foundation

enum Trouble: Error { case one, two }

/* `as NSError` takes every error: nothing is thrown on, and the function has a value on every way. */
func code(_ path: String) -> String {
    do { return try String(contentsOfFile: path, encoding: .utf8) } catch let e as NSError { return "\(e.domain) \(e.code)" }
}
func own(_ t: Trouble?) -> Int {
    do {
        if let t { throw t }
        return -1
    } catch Trouble.two {
        return 100
    } catch let error as NSError {
        return error.code
    }
}
func plain(_ body: () throws -> Void) -> String {
    do { try body() } catch _ as NSError { return "error" }
    return "none"
}
/* This one can miss, so the function throws. */
func some(_ body: () throws -> Void) throws -> String {
    do { try body() } catch let e as CocoaError { return "cocoa \(e.code.rawValue)" }
    return "none"
}
