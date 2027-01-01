import Darwin

// Unsigned base-128 varints with explicit overflow and truncation checks.
struct Varints {
    var bytes: [UInt8] = []
    var offset = 0

    mutating func write(_ value: UInt64) {
        var rest = value
        while rest >= 128 {
            bytes.append(UInt8(rest & 127) | 128)
            rest >>= 7
        }
        bytes.append(UInt8(rest))
    }

    mutating func read() -> UInt64? {
        var value: UInt64 = 0
        var shift = 0
        while offset < bytes.count {
            let byte = bytes[offset]
            offset += 1
            if shift == 63 && byte > 1 { return nil }
            value |= UInt64(byte & 127) << shift
            if byte < 128 { return value }
            shift += 7
        }
        return nil
    }
}

func hex(_ bytes: [UInt8]) -> [UInt8] {
    let alphabet = Array("0123456789abcdef".utf8)
    var result: [UInt8] = []
    result.reserveCapacity(bytes.count * 2)
    for byte in bytes {
        result.append(alphabet[Int(byte >> 4)])
        result.append(alphabet[Int(byte & 15)])
    }
    return result
}

func unhex(_ bytes: [UInt8]) -> [UInt8]? {
    var table = [UInt8](repeating: 255, count: 256)
    for i in 0..<10 { table[48 + i] = UInt8(i) }
    for i in 0..<6 {
        table[97 + i] = UInt8(i + 10)
        table[65 + i] = UInt8(i + 10)
    }
    guard bytes.count % 2 == 0 else { return nil }
    var result: [UInt8] = []
    var i = 0
    while i < bytes.count {
        let a = table[Int(bytes[i])]
        let b = table[Int(bytes[i + 1])]
        guard a < 16 && b < 16 else { return nil }
        result.append(a * 16 + b)
        i += 2
    }
    return result
}

// Base85 without delimiters or zero shortcuts. A final partial group of
// n bytes uses n+1 digits. The decoder restores omitted digits with 'u'.
func base85(_ bytes: [UInt8]) -> [UInt8] {
    var output: [UInt8] = []
    var group = [UInt8](repeating: 0, count: 5)
    var p = 0
    while p < bytes.count {
        let size = min(bytes.count - p, 4)
        var word: UInt32 = 0
        for i in 0..<4 {
            word <<= 8
            if i < size { word |= UInt32(bytes[p + i]) }
        }
        for j in 0..<5 {
            group[4 - j] = UInt8(word % 85) + 33
            word /= 85
        }
        output.append(contentsOf: group.prefix(size + 1))
        p += size
    }
    return output
}

func unbase85(_ digits: [UInt8]) -> [UInt8]? {
    var result: [UInt8] = []
    var begin = 0
    while begin < digits.count {
        let size = min(digits.count - begin, 5)
        if size == 1 { return nil }
        var word: UInt64 = 0
        for i in 0..<5 {
            let digit: UInt8 = i < size ? digits[begin + i] : 117
            guard digit >= 33 && digit <= 117 else { return nil }
            word = word * 85 + UInt64(digit - 33)
        }
        guard word <= 0xffff_ffff else { return nil }
        for i in 0..<(size - 1) {
            result.append(UInt8((word >> (24 - 8 * i)) & 255))
        }
        begin += size
    }
    return result
}

func messages(_ count: Int) -> [[UInt64]] {
    var seed: UInt64 = 18271
    var buffer: [[UInt64]] = []
    for n in 0..<count {
        var row: [UInt64] = [0, 127, 128, 16383, 16384, UInt64.max]
        for k in 0..<(85 + n % 17) {
            seed = seed &* 6364136223846793005 &+ 1
            row.append(seed >> ((k * 11) % 64))
        }
        buffer.append(row)
    }
    return buffer
}

@inline(never)
func transcode(_ messages: [[UInt64]]) -> UInt64 {
    var digest: UInt64 = 0
    var tails = 0
    for message in messages {
        var writer = Varints()
        for number in message { writer.write(number) }
        tails |= 1 << (writer.bytes.count % 4)

        let encoded = base85(writer.bytes)
        let text = hex(writer.bytes)
        let binary = unbase85(encoded)!
        let fromHex = unhex(text)!
        precondition(binary == fromHex && binary == writer.bytes)
        var reader = Varints(bytes: binary)
        for expected in message {
            let decoded = reader.read()!
            precondition(decoded == expected)
            digest = digest &* 65537 ^ decoded
        }
        precondition(reader.offset == binary.count)
        for digit in encoded { digest = digest &* 31 &+ UInt64(digit) }
        for digit in text { digest = digest &* 257 ^ UInt64(digit) }
    }
    var overflow = Varints(bytes: [UInt8](repeating: 255, count: 10))
    let invalid = overflow.read()
    precondition(tails == 15 && invalid == nil && unhex([70]) == nil)
    precondition(unbase85([33]) == nil && unbase85([117, 117, 117, 117, 117]) == nil)
    return digest
}

let batches = messages(450)
var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = transcode(batches)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
