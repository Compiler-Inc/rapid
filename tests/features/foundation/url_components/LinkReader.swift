import Foundation

struct LinkReader {
    let url: URL

    init?(_ text: String) {
        guard let url = URL(string: text), url.scheme != nil else { return nil }
        self.url = url
    }

    func value(of name: String) -> String? {
        let components = URLComponents(url: url, resolvingAgainstBaseURL: false)
        return components?.queryItems?.first { $0.name == name }?.value
    }

    var parts: [String] {
        return [
            url.scheme ?? "-",
            url.host ?? "-",
            url.path,
            url.lastPathComponent,
            url.pathExtension,
            url.fragment ?? "-",
        ]
    }

    func sibling(_ name: String) -> URL {
        return url.deletingLastPathComponent().appendingPathComponent(name)
    }
}
