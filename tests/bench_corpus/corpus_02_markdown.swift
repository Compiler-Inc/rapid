import Darwin

// Tokens keep byte ranges into the original paragraph, including link labels.
struct Span {
    enum Kind: Int {
        case text, emphasis, strong, code, link, escape
    }

    let kind: Kind
    let body: Range<Int>
    let target: Range<Int>?
}

struct InlineScanner {
    let bytes: [UInt8]
    var spans: [Span] = []

    func run(of marker: UInt8, at start: Int, until end: Int) -> Int {
        var p = start
        while p < end && bytes[p] == marker { p += 1 }
        return p - start
    }

    func closing(_ marker: UInt8, width: Int, from start: Int, to end: Int) -> Int? {
        var p = start
        while p < end {
            if bytes[p] == marker {
                let size = run(of: marker, at: p, until: end)
                if size == width { return p }
                p += size
            } else if bytes[p] == 92 && marker != 96 {
                p += 2
            } else {
                p += 1
            }
        }
        return nil
    }

    // Link destinations can contain balanced parentheses or escaped punctuation.
    func destination(_ start: Int, end: Int) -> Range<Int>? {
        var depth = 1
        var p = start
        while p < end {
            switch bytes[p] {
            case 40: depth += 1
            case 41:
                depth -= 1
                if depth == 0 { return start..<p }
            case 92: p += 1
            case 10: return nil
            default: break
            }
            p += 1
        }
        return nil
    }

    mutating func scan(_ range: Range<Int>) {
        var plain = range.lowerBound
        var p = plain
        let end = range.upperBound
        while p < end {
            let marker = bytes[p]
            var token: Span?
            var after = p + 1
            if marker == 92 && after < end {
                token = Span(kind: .escape, body: after..<(after + 1), target: nil)
                after += 1
            } else if marker == 91 {
                if let bracket = closing(93, width: 1, from: after, to: end),
                   bracket + 1 < end, bytes[bracket + 1] == 40,
                   let url = destination(bracket + 2, end: end) {
                    token = Span(kind: .link, body: after..<bracket, target: url)
                    after = url.upperBound + 1
                }
            } else if marker == 42 || marker == 95 || marker == 96 {
                let width = run(of: marker, at: p, until: end)
                after = p + width
                if let close = closing(marker, width: width, from: after, to: end) {
                    let style: Span.Kind = marker == 96 ? .code : (width == 2 ? .strong : .emphasis)
                    token = Span(kind: style, body: after..<close, target: nil)
                    after = close + width
                }
            }
            if let span = token {
                if p > plain {
                    spans.append(Span(kind: .text, body: plain..<p, target: nil))
                }
                spans.append(span)
                if span.kind == .emphasis || span.kind == .strong || span.kind == .link {
                    scan(span.body)
                }
                plain = after
            }
            p = after
        }
        if plain < end { spans.append(Span(kind: .text, body: plain..<end, target: nil)) }
    }
}

func paragraphs(_ count: Int) -> [[UInt8]] {
    let fragments = [
        "**bold and _soft_** near `a*b`", "[see *details*](/notes/v(3))",
        "unclosed [link](a(b) and café", "``a ` and b`` then \\*literal\\*",
        "plain text and _small_ words", "[inline](/docs/\\(v\\)) **ok**"
    ]
    var lines: [[UInt8]] = []
    for i in 0..<count {
        let a = fragments[i % fragments.count]
        let b = fragments[(i / 5 + 1) % fragments.count]
        lines.append(Array("Item \(i) – \(a) with \(b).".utf8))
    }
    return lines
}

@inline(never)
func indexDocument(_ lines: [[UInt8]]) -> UInt64 {
    var frequencies = [Int](repeating: 0, count: 6)
    var digest: UInt64 = 7
    for line in lines {
        var scanner = InlineScanner(bytes: line)
        scanner.scan(0..<line.count)
        for span in scanner.spans {
            frequencies[span.kind.rawValue] += 1
            digest = digest &* 31 &+ UInt64(span.kind.rawValue)
            for byte in line[span.body] { digest = digest &* 257 ^ UInt64(byte) }
            if let target = span.target {
                for byte in line[target] { digest = digest &* 33 ^ UInt64(byte) }
            }
        }
    }
    for count in frequencies {
        precondition(count > 0)
        digest = digest &* 65537 &+ UInt64(count)
    }
    return digest
}

let document = paragraphs(12000)
var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = indexDocument(document)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
