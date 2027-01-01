import Darwin

func makeTable() -> [UInt32] {
    var table: [UInt32] = []
    for index in 0..<256 {
        var entry = UInt32(index)
        for _ in 0..<8 {
            let next = entry >> 1
            entry = entry & 1 == 0 ? next : next ^ 0xedb88320
        }
        table.append(entry)
    }
    return table
}

struct Checksums {
    var crc: UInt32 = 0xffff_ffff
    var a: UInt32 = 1
    var b: UInt32 = 0

    mutating func update(_ bytes: ArraySlice<UInt8>, table: [UInt32]) {
        var remainder = crc
        var first = a
        var second = b
        var block = 0
        for byte in bytes {
            let index = Int((remainder ^ UInt32(byte)) & 255)
            remainder = table[index] ^ (remainder >> 8)
            first += UInt32(byte)
            second += first
            block += 1
            // Reduce in batches small enough to fit both accumulators.
            if block == 4096 {
                first %= 65521
                second %= 65521
                block = 0
            }
        }
        crc = remainder
        a = first % 65521
        b = second % 65521
    }

    var crc32: UInt32 { ~crc }
    var adler32: UInt32 { (b << 16) | a }
}

struct SipHash24 {
    var v0: UInt64
    var v1: UInt64
    var v2: UInt64
    var v3: UInt64

    init(_ k0: UInt64, _ k1: UInt64) {
        v0 = k0 ^ 0x736f6d6570736575
        v1 = k1 ^ 0x646f72616e646f6d
        v2 = k0 ^ 0x6c7967656e657261
        v3 = k1 ^ 0x7465646279746573
    }

    func rotate(_ x: UInt64, _ bits: Int) -> UInt64 {
        (x << bits) | (x >> (64 - bits))
    }

    mutating func round() {
        v0 &+= v1
        v1 = rotate(v1, 13) ^ v0
        v0 = rotate(v0, 32)
        v2 &+= v3
        v3 = rotate(v3, 16) ^ v2
        v0 &+= v3
        v3 = rotate(v3, 21) ^ v0
        v2 &+= v1
        v1 = rotate(v1, 17) ^ v2
        v2 = rotate(v2, 32)
    }

    mutating func absorb(_ word: UInt64) {
        v3 ^= word
        round()
        round()
        v0 ^= word
    }

    mutating func digest(_ bytes: ArraySlice<UInt8>) -> UInt64 {
        var word: UInt64 = 0
        var shift = 0
        for byte in bytes {
            word |= UInt64(byte) << shift
            shift += 8
            if shift == 64 {
                absorb(word)
                word = 0
                shift = 0
            }
        }
        absorb(word | (UInt64(bytes.count) << 56))
        v2 ^= 255
        for _ in 0..<4 { round() }
        return v0 ^ v1 ^ v2 ^ v3
    }
}

func verifyVectors(_ table: [UInt32]) {
    var check = Checksums()
    check.update(Array("123456789".utf8)[...], table: table)
    precondition(check.crc32 == 0xcbf43926 && check.adler32 == 0x091e01de)

    let input = (0..<15).map { UInt8($0) }
    var empty = SipHash24(0x0706050403020100, 0x0f0e0d0c0b0a0908)
    var partial = empty
    let a = empty.digest(input.prefix(0))
    let b = partial.digest(input[...])
    precondition(a == 0x726fdb47dd0e0e31 && b == 0xa129ca6149be45e5)
}

func packetData(_ length: Int) -> [UInt8] {
    var bytes: [UInt8] = []
    bytes.reserveCapacity(length)
    var random: UInt32 = 1973
    for _ in 0..<length {
        random = random &* 22695477 &+ 1
        bytes.append(UInt8(random >> 24))
    }
    return bytes
}

@inline(never)
func fingerprint(_ bytes: [UInt8]) -> UInt64 {
    let table = makeTable()
    verifyVectors(table)
    var whole = Checksums()
    whole.update(bytes[...], table: table)

    var streamed = Checksums()
    var result: UInt64 = 1
    var start = 0
    while start < bytes.count {
        let size = 33 + Int(bytes[start]) * 5
        let end = min(bytes.count, start + size)
        let packet = bytes[start..<end]
        streamed.update(packet, table: table)
        var hash = SipHash24(UInt64(start), UInt64(end))
        result = result &* 65599 ^ hash.digest(packet)
        start = end
    }
    precondition(whole.crc32 == streamed.crc32 && whole.adler32 == streamed.adler32)
    return result ^ (UInt64(whole.crc32) << 32) ^ UInt64(whole.adler32)
}

let data = packetData(1_100_003)
var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = fingerprint(data)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
