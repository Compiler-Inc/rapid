struct Permissions: OptionSet {
    let rawValue: UInt8

    static let read = Permissions(rawValue: 1 << 0)
    static let write = Permissions(rawValue: 1 << 1)
    static let share = Permissions(rawValue: 1 << 3)
    static let erase = Permissions(rawValue: 1 << 7)

    static let editor: Permissions = [.read, .write]
    static let all: Permissions = [.editor, .share, .erase]
}

extension Permissions {
    var names: [String] {
        var result: [String] = []
        if contains(.read) { result.append("read") }
        if contains(.write) { result.append("write") }
        if contains(.share) { result.append("share") }
        if contains(.erase) { result.append("erase") }
        return result
    }
}
