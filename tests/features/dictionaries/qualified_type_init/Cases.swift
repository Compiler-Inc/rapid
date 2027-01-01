import Foundation

func makeURLs() -> [String: Foundation.URL] {
    var map = [String: Foundation.URL]()
    map["home"] = URL(string: "https://example.com")!
    return map
}

func makeEntries() -> [String: (flag: Bool?, url: Foundation.URL)] {
    var table = [String: (flag: Bool?, url: Foundation.URL)]()
    table["a"] = (flag: true, url: URL(string: "https://example.org")!)
    return table
}
