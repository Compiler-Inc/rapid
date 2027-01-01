struct FilePath {
    var text: String

    var isAbsolute: Bool { text.hasPrefix("/") }

    var fileExtension: String? {
        guard let dot = text.lastIndex(of: ".") else { return nil }
        return String(text[text.index(after: dot)...])
    }

    var name: String {
        guard let slash = text.lastIndex(of: "/") else { return text }
        return String(text[slash...].dropFirst())
    }

    func has(_ ending: String) -> Bool {
        return text.hasSuffix("." + ending)
    }
}
