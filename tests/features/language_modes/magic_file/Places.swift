func place(_ file: String = #file, _ id: String = #fileID, _ path: String = #filePath) -> [Bool] {
    [file == id, file == path]
}

func placeHere() -> [Bool] {
    place()
}

struct Origin {
    let file = #file
    let short = #file.split(separator: "/").count == 2

    static func describe() -> String {
        let origin = Origin()
        return "\(origin.file == #fileID) \(origin.short) \(origin.file.hasSuffix("Places.swift"))"
    }
}
