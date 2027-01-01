import Foundation

struct Entry {
    let code: Int
    let title: String
    let amount: Double
    let flags: UInt32

    var line: String {
        return String(format: "%04ld %-6.1f| %8.3f %x", code, amount, amount, flags)
    }

    var tag: String {
        return String(format: "%@-%02ld", title, code)
    }
}
