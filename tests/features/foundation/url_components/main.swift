import Foundation

let route = Route(path: "/v2/find me", query: [("q", "red & blue"), ("page", "3"), ("flag", nil)], port: 8443)
let url = route.url(host: "api.example.com")
print(url?.absoluteString ?? "none")
print(Route(path: "/").url(host: "example.org")?.absoluteString ?? "none")
if let text = url?.absoluteString, let reader = LinkReader(text) {
    print(reader.value(of: "q") ?? "none", reader.value(of: "page") ?? "none", reader.value(of: "flag") == nil)
}
if let reader = LinkReader("https://example.com/docs/guide/intro.html?x=1#top") {
    print(reader.parts)
    print(reader.sibling("next.html").path, reader.url.port ?? -1)
}
print(LinkReader("just/a/path") == nil)
print(URL(string: "../c", relativeTo: URL(string: "https://example.com/a/b/d"))?.absoluteString ?? "none")
