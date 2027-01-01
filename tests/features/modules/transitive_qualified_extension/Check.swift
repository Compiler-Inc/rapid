import ModMid

func checkStrings(_ text: String) -> String {
    let ok = text.starts(with: "a") && text.hasSuffix("c")
    let head = String(text.prefix(1))
    return "\(greet(head)) \(ok)"
}
