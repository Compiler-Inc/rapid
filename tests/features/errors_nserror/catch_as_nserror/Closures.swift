import Foundation

/* Whether a closure throws is told by its text. */
func closures() -> [Int] {
    var seen: [Int] = []
    let quiet = { (path: String) in
        do { try FileManager.default.removeItem(atPath: path) } catch let e as NSError { seen.append(e.code) }
    }
    let f: (String) -> Void = quiet
    f("/none/such")
    return seen
}
