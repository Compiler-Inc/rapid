import Darwin

// A shared scalar grammar for table headers and two-level mapping documents.
enum SyntaxError: Error {
    case missingToken
    case invalidValue
    case trailingInput
    case invalidIndent
}

struct Cursor {
    let bytes: [UInt8]
    var index = 0

    var next: UInt8? {
        index < bytes.count ? bytes[index] : nil
    }

    mutating func spaces() {
        while next == 32 || next == 9 { index += 1 }
    }

    mutating func require(_ byte: UInt8) throws {
        guard next == byte else { throw SyntaxError.missingToken }
        index += 1
    }
}

protocol Parser {
    associatedtype Output
    func run(_ input: inout Cursor) throws -> Output
}

struct Before<Body: Parser, Suffix: Parser>: Parser {
    let body: Body
    let suffix: Suffix

    func run(_ input: inout Cursor) throws -> Body.Output {
        let output = try body.run(&input)
        _ = try suffix.run(&input)
        return output
    }
}

struct Then<Prefix: Parser, Body: Parser>: Parser {
    let prefix: Prefix
    let body: Body

    func run(_ input: inout Cursor) throws -> Body.Output {
        _ = try prefix.run(&input)
        return try body.run(&input)
    }
}

extension Parser {
    func before<P: Parser>(_ suffix: P) -> Before<Self, P> {
        Before(body: self, suffix: suffix)
    }

    func then<P: Parser>(_ body: P) -> Then<Self, P> {
        Then(prefix: self, body: body)
    }
}

enum Scalar: Equatable {
    case number(Int)
    case text(String)
    case flag(Bool)

    var digest: UInt64 {
        switch self {
        case .number(let n): return UInt64(bitPattern: Int64(n)) &* 31
        case .flag(let value): return value ? 7 : 11
        case .text(let string):
            var result: UInt64 = 13
            for c in string.utf8 { result = result &* 257 ^ UInt64(c) }
            return result
        }
    }
}

struct Punctuation: Parser {
    let byte: UInt8

    func run(_ input: inout Cursor) throws -> UInt8 {
        input.spaces()
        try input.require(byte)
        input.spaces()
        return byte
    }
}

struct Identifier: Parser {
    func run(_ input: inout Cursor) throws -> String {
        let start = input.index
        while let c = input.next {
            if (c >= 97 && c <= 122) || c == 95 {
                input.index += 1
            } else {
                break
            }
        }
        guard input.index > start else { throw SyntaxError.missingToken }
        return String(decoding: input.bytes[start..<input.index], as: UTF8.self)
    }
}

struct NumberParser: Parser {
    func run(_ input: inout Cursor) throws -> Scalar {
        let start = input.index
        if input.next == 45 { input.index += 1 }
        while let c = input.next, c >= 48 && c <= 57 { input.index += 1 }
        let token = String(decoding: input.bytes[start..<input.index], as: UTF8.self)
        guard let number = Int(token) else { throw SyntaxError.invalidValue }
        return .number(number)
    }
}

struct QuotedField: Parser {
    func run(_ input: inout Cursor) throws -> Scalar {
        try input.require(34)
        var bytes: [UInt8] = []
        while let c = input.next, c != 34 {
            input.index += 1
            if c == 92 {
                guard let escaped = input.next, escaped == 34 || escaped == 92 else {
                    throw SyntaxError.invalidValue
                }
                input.index += 1
                bytes.append(escaped)
            } else {
                bytes.append(c)
            }
        }
        return .text(String(decoding: bytes, as: UTF8.self))
    }
}

struct BooleanParser: Parser {
    func run(_ input: inout Cursor) throws -> Scalar {
        let name = try Identifier().run(&input)
        if name == "true" { return .flag(true) }
        if name == "false" { return .flag(false) }
        throw SyntaxError.invalidValue
    }
}

struct Grammar {
    let yaml: Bool
    let quoted = QuotedField().before(Punctuation(byte: 34))
    let table = Punctuation(byte: 91).then(Identifier()).before(Punctuation(byte: 93))
    let heading = Identifier().before(Punctuation(byte: 58))

    func read(_ document: String) -> [String: Scalar]? {
        do {
            var result: [String: Scalar] = [:]
            var section = ""
            let name = Identifier().before(Punctuation(byte: yaml ? 58 : 61))
            for line in document.split(separator: "\n") {
                var input = Cursor(bytes: Array(line.utf8))
                input.spaces()
                if input.next == 35 || input.next == nil { continue }
                let header = yaml ? input.index == 0 : input.next == 91
                if header {
                    if yaml {
                        section = try heading.run(&input)
                    } else {
                        section = try table.run(&input)
                    }
                } else {
                    guard !section.isEmpty, !yaml || input.index == 2 else {
                        throw SyntaxError.invalidIndent
                    }
                    let key = try name.run(&input)
                    let value: Scalar
                    switch input.next {
                    case 34: value = try quoted.run(&input)
                    case 116, 102: value = try BooleanParser().run(&input)
                    default: value = try NumberParser().run(&input)
                    }
                    result[section + "." + key] = value
                }
                input.spaces()
                if input.next != nil && input.next != 35 { throw SyntaxError.trailingInput }
            }
            return result
        } catch {
            return nil
        }
    }
}

struct Documents {
    let toml: String
    let yaml: String
}

func configs(_ count: Int) -> [Documents] {
    var documents: [Documents] = []
    for n in 0..<count {
        let title = "\"set #\(n) \\\"west\\\"\""
        let enabled = n % 3 == 0 ? "true" : "false"
        let limit = n % 201 - 100
        let a = "[job]\nname = \(title)\nlimit = \(limit) # bound\n[log]\nactive = \(enabled)"
        let b = "job:\n  name: \(title)\n  limit: \(limit)\nlog:\n  active: \(enabled) # flag"
        documents.append(Documents(toml: a, yaml: b))
    }
    return documents
}

@inline(never)
func compareFormats(_ corpus: [Documents]) -> UInt64 {
    let tables = Grammar(yaml: false)
    let maps = Grammar(yaml: true)
    var digest: UInt64 = 19
    for pair in corpus {
        let a = tables.read(pair.toml)!
        let b = maps.read(pair.yaml)!
        precondition(a == b && a.count == 3)
        for key in ["job.name", "job.limit", "log.active"] {
            digest = digest &* 65537 ^ a[key]!.digest
        }
    }
    var rejected = 0
    for invalid in ["a:\n x: 2", "a:\n  x: -", "a:\n  x: \"", "a:\n  x: 4b"] {
        if maps.read(invalid) == nil {
            rejected += 1
        }
    }
    precondition(rejected == 4)
    return digest ^ UInt64(rejected)
}

let files = configs(1200)
var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = compareFormats(files)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
