let pattern = #"\d+\.\d* "quoted" \n"#

func command(_ path: String) -> String {
    return #"open "C:\new\\#(path)" \(ignored)"#
}

let deep = ##"a "# inside and \#(not used) but \##(6 * 7)"##

let block = #"""
    {"key": "va\lue"}
    """inner"""
    """#

func lineLengths(_ text: String) -> [Int] {
    let lines: [Substring] = text.split(separator: "\n", omittingEmptySubsequences: false)
    return lines.map { $0.count }
}

func letterLengths(_ name: String) -> [Int] {
    return lineLengths(letter(to: name, 250))
}
