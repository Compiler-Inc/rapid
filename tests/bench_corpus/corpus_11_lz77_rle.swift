import Darwin

// Packet types use one tag byte. Literals have lengths 1...128, runs and
// back-references have lengths 3...66. Distances are little-endian.
struct Encoder {
    let bytes: [UInt8]
    var output: [UInt8] = []
    var head = [Int](repeating: -1, count: 4096)
    var older: [Int]
    var literal = 0
    var runs = 0
    var matches = 0

    init(_ bytes: [UInt8]) {
        self.bytes = bytes
        older = Array(repeating: -1, count: bytes.count)
    }

    func bucket(_ p: Int) -> Int {
        let prefix = Int(bytes[p]) * 257 + Int(bytes[p + 1])
        return (prefix * 31 + Int(bytes[p + 2])) & 4095
    }

    mutating func remember(_ p: Int) {
        guard p + 2 < bytes.count else { return }
        let slot = bucket(p)
        older[p] = head[slot]
        head[slot] = p
    }

    mutating func flush(to end: Int) {
        while literal < end {
            let length = min(128, end - literal)
            output.append(UInt8(length - 1))
            output.append(contentsOf: bytes[literal..<(literal + length)])
            literal += length
        }
    }

    func longest(at p: Int, limit: Int) -> (length: Int, distance: Int) {
        var best = 0
        var distance = 0
        var candidate = head[bucket(p)]
        var budget = 12
        while candidate >= 0 && p - candidate <= 8192 && budget > 0 {
            var size = 0
            while size < limit && bytes[candidate + size] == bytes[p + size] {
                size += 1
            }
            if size > best {
                best = size
                distance = p - candidate
                if size == limit { break }
            }
            candidate = older[candidate]
            budget -= 1
        }
        return (best, distance)
    }

    mutating func compress() -> [UInt8] {
        var p = 0
        while p + 2 < bytes.count {
            let limit = min(66, bytes.count - p)
            var run = 1
            while run < limit && bytes[p + run] == bytes[p] { run += 1 }
            var step = 1
            if run >= 3 {
                flush(to: p)
                output.append(UInt8(128 + run - 3))
                output.append(bytes[p])
                runs += 1
                step = run
            } else {
                let match = longest(at: p, limit: limit)
                if match.length >= 4 {
                    flush(to: p)
                    output.append(UInt8(192 + match.length - 3))
                    output.append(UInt8(match.distance & 255))
                    output.append(UInt8(match.distance >> 8))
                    matches += 1
                    step = match.length
                }
            }
            for offset in 0..<step { remember(p + offset) }
            p += step
            if step > 1 { literal = p }
        }
        flush(to: bytes.count)
        return output
    }
}

func expand(_ stream: [UInt8]) -> [UInt8]? {
    var bytes: [UInt8] = []
    var p = 0
    while p < stream.count {
        let tag = Int(stream[p])
        p += 1
        if tag < 128 {
            let end = p + tag + 1
            guard end <= stream.count else { return nil }
            bytes.append(contentsOf: stream[p..<end])
            p = end
        } else if tag < 192 {
            guard p < stream.count else { return nil }
            for _ in 0..<((tag & 63) + 3) { bytes.append(stream[p]) }
            p += 1
        } else {
            guard p + 1 < stream.count else { return nil }
            let distance = Int(stream[p]) + Int(stream[p + 1]) * 256
            p += 2
            guard distance > 0 && distance <= bytes.count else { return nil }
            // Copy one byte at a time to support overlapping matches.
            for _ in 0..<((tag & 63) + 3) {
                let next = bytes[bytes.count - distance]
                bytes.append(next)
            }
        }
    }
    return bytes
}

func blocks(_ count: Int) -> [[UInt8]] {
    var data: [[UInt8]] = []
    var rng: UInt32 = 777
    for block in 0..<count {
        var buffer: [UInt8] = []
        for line in 0..<120 {
            buffer += Array("packet=\(line % 19);zone=\(block % 5);payload=".utf8)
            for _ in 0..<(line % 23) {
                rng = rng &* 1664525 &+ 1013904223
                buffer.append(UInt8(rng >> 24))
            }
            buffer += [UInt8](repeating: 0, count: line % 37)
            buffer += Array("abcabcabcabcabcabc\n".utf8)
        }
        data.append(buffer)
    }
    return data
}

@inline(never)
func roundTrip(_ data: [[UInt8]]) -> UInt64 {
    var digest: UInt64 = 17
    for source in data {
        var encoder = Encoder(source)
        let compressed = encoder.compress()
        let decoded = expand(compressed)!
        precondition(decoded == source && encoder.matches > 0 && encoder.runs > 0)
        for byte in compressed { digest = digest &* 131 ^ UInt64(byte) }
        for byte in decoded { digest = digest &* 33 &+ UInt64(byte) }
    }
    precondition(expand([192, 0, 0]) == nil && expand([1, 65]) == nil)
    return digest
}

let payloads = blocks(96)
var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = roundTrip(payloads)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
