import Foundation

struct Route {
    var path: String
    var query: [(name: String, value: String?)] = []
    var port: Int?

    func url(host: String) -> URL? {
        var components = URLComponents()
        components.scheme = "https"
        components.host = host
        components.port = port
        components.path = path
        if !query.isEmpty {
            components.queryItems = query.map { URLQueryItem(name: $0.name, value: $0.value) }
        }
        return components.url
    }
}
