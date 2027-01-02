func filterNonEmpty(_ a: String?, _ b: String?) -> [String?] {
    let allKeys: [String?] = [
        [a],
        [b],
    ]
    .joined()
    .compactMap { $0 }
    .filter { !$0.isEmpty }
    return allKeys
}

func filterNamedParam(_ a: String?, _ b: String?) -> [String?] {
    let allKeys: [String?] = [
        [a],
        [b],
    ]
    .joined()
    .compactMap { $0 }
    .filter { key in !key.isEmpty }
    return allKeys
}

func filterMethodCall(_ a: String?, _ b: String?) -> [String?] {
    let allKeys: [String?] = [
        [a],
        [b],
    ]
    .joined()
    .compactMap { $0 }
    .filter { $0.hasPrefix("h") }
    return allKeys
}

print(filterNonEmpty("hi", nil))
print(filterNonEmpty("", "ok"))
print(filterNamedParam("yes", ""))
print(filterMethodCall("hello", "world"))
