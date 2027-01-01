import Darwin

// Parse a constrained absolute-form request and aggregate equivalent routes.
struct Request {
    var method: String
    var host: String
    var path: String
    var query: [String: String]
    var headers: [String: [String]]

    func accepts(_ encoding: String) -> Bool {
        guard let values = headers["accept-encoding"] else { return false }
        for value in values {
            for item in value.split(separator: ",") {
                if trim(item) == encoding { return true }
            }
        }
        return false
    }
}

func trim(_ field: Substring) -> Substring {
    var remaining = field
    while remaining.first == " " || remaining.first == "\t" {
        remaining = remaining.dropFirst()
    }
    while remaining.last == " " || remaining.last == "\t" {
        remaining = remaining.dropLast()
    }
    return remaining
}

func digit(_ byte: UInt8) -> UInt8? {
    switch byte {
    case 48...57: return byte - 48
    case 65...70: return byte - 55
    case 97...102: return byte - 87
    default: return nil
    }
}

func unescape(_ component: Substring, form: Bool) -> String? {
    let source = Array(component.utf8)
    var decoded: [UInt8] = []
    decoded.reserveCapacity(source.count)
    var p = 0
    while p < source.count {
        let byte = source[p]
        if byte == 37 {
            guard p + 2 < source.count,
                  let hi = digit(source[p + 1]), let lo = digit(source[p + 2]) else {
                return nil
            }
            decoded.append(hi * 16 + lo)
            p += 3
        } else {
            decoded.append(byte == 43 && form ? 32 : byte)
            p += 1
        }
    }
    return String(decoding: decoded, as: UTF8.self)
}

func parseRequest(_ raw: String) -> Request? {
    let lines = raw.split(separator: "\r\n", omittingEmptySubsequences: false)
    guard let first = lines.first else { return nil }
    let fields = first.split(separator: " ")
    guard fields.count == 3, fields[2] == "HTTP/1.1", fields[1].hasPrefix("https://") else {
        return nil
    }

    let url = fields[1].dropFirst(8)
    let parts = url.split(separator: "/", maxSplits: 1)
    guard parts.count == 2 else { return nil }
    let host = parts[0].lowercased()
    let route = parts[1].split(separator: "?", maxSplits: 1)
    guard let rawPath = route.first, let path = unescape(rawPath, form: false) else {
        return nil
    }
    var query: [String: String] = [:]
    if route.count == 2 {
        for pair in route[1].split(separator: "&") {
            let kv = pair.split(separator: "=", maxSplits: 1, omittingEmptySubsequences: false)
            guard kv.count == 2, let key = unescape(kv[0], form: true),
                  let value = unescape(kv[1], form: true) else { return nil }
            query[key] = value
        }
    }

    var headers: [String: [String]] = [:]
    for line in lines.dropFirst() {
        if line.isEmpty {
            return Request(method: String(fields[0]), host: host, path: path,
                           query: query, headers: headers)
        }
        let pair = line.split(separator: ":", maxSplits: 1, omittingEmptySubsequences: false)
        guard pair.count == 2 && !pair[0].isEmpty else { return nil }
        let name = pair[0].lowercased()
        headers[name, default: []].append(String(trim(pair[1])))
    }
    return nil
}

func traffic(_ size: Int) -> [String] {
    var requests: [String] = []
    for i in 0..<size {
        let term = i % 11 == 0 ? "bad%0x" : "caf%C3%A9+no.\(i % 67)"
        let host = "Node\(i % 7).test"
        let codec = i % 3 == 0 ? "gzip" : "identity"
        let url = "https://\(host)/api%20v2/\(i % 29)?q=\(term)&page=\(i % 17)"
        let line = "GET \(url) HTTP/1.1\r\nHost: \(host)\r\n"
        let values = "Accept-Encoding: br, deflate\r\nACCEPT-encoding:\t\(codec) \r\n"
        requests.append(line + values + "Trace: \(i):local\r\n\r\n")
    }
    return requests
}

@inline(never)
func routeRequests(_ requests: [String]) -> UInt64 {
    var counts: [String: Int] = [:]
    var rejected = 0
    var digest: UInt64 = 19
    for raw in requests {
        guard let req = parseRequest(raw) else {
            rejected += 1
            continue
        }
        let route = req.method + " " + req.host + "/" + req.path
        counts[route, default: 0] += 1
        let page = Int(req.query["page"]!)!
        let weight = req.accepts("gzip") ? 7 : 1
        digest = digest &* 65599 &+ UInt64(counts[route]! * weight + page)
        for byte in req.query["q"]!.utf8 { digest = digest &* 131 ^ UInt64(byte) }
        for byte in req.headers["trace"]![0].utf8 { digest = digest &* 31 ^ UInt64(byte) }
    }
    precondition(rejected == (requests.count + 10) / 11)
    return digest ^ UInt64(counts.count + rejected)
}

let inbound = traffic(1500)
var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = routeRequests(inbound)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
