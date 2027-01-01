import Darwin

// Intern words once, then count document frequency and adjacent word n-grams.
// The input alphabet contains accented letters with ASCII punctuation.
struct Vocabulary {
    var ids: [String: Int] = [:]
    var words: [String] = []
    var frequency: [Int] = []
    var documents: [Int] = []

    mutating func intern(_ bytes: ArraySlice<UInt8>) -> Int {
        let key = String(decoding: bytes, as: UTF8.self).lowercased()
        if let known = ids[key] {
            frequency[known] += 1
            return known
        }
        let id = words.count
        ids[key] = id
        words.append(key)
        frequency.append(1)
        documents.append(0)
        return id
    }
}

struct Concordance {
    var vocabulary = Vocabulary()
    var pairs: [UInt64: Int] = [:]
    var triples: [UInt64: Int] = [:]
    var tokens = 0

    func isLetter(_ byte: UInt8) -> Bool {
        switch byte {
        case 48...57, 65...90, 97...122, 128...255: return true
        default: return false
        }
    }

    mutating func ingest(_ line: [UInt8]) {
        var seen: Set<Int> = []
        var previous: UInt64 = 0
        var length = 0
        var i = 0
        while i < line.count {
            if !isLetter(line[i]) {
                if line[i] == 46 || line[i] == 33 {
                    previous = 0
                    length = 0
                }
                i += 1
                continue
            }
            let begin = i
            while i < line.count {
                if isLetter(line[i]) {
                    i += 1
                } else if line[i] == 39 && i + 1 < line.count && isLetter(line[i + 1]) {
                    i += 1
                } else {
                    break
                }
            }
            let id = vocabulary.intern(line[begin..<i])
            precondition(id < 65536)
            seen.insert(id)
            let gram = (previous << 16) | UInt64(id)
            let pair = gram & 0xffff_ffff
            if length > 0 { pairs[pair, default: 0] += 1 }
            if length > 1 { triples[gram, default: 0] += 1 }
            previous = pair
            length += 1
            tokens += 1
        }
        for id in seen { vocabulary.documents[id] += 1 }
    }

    // Sorting the keys makes the digest independent of randomized hash iteration.
    func fingerprint() -> UInt64 {
        var result = UInt64(tokens)
        for i in vocabulary.words.indices {
            for byte in vocabulary.words[i].utf8 {
                result = result &* 257 &+ UInt64(byte)
            }
            result ^= UInt64(vocabulary.frequency[i] * 31 + vocabulary.documents[i])
        }
        for pair in pairs.keys.sorted() {
            result = (result &* 16777619) ^ pair ^ UInt64(pairs[pair]!)
        }
        for triple in triples.keys.sorted() {
            result = (result &* 65537) ^ triple ^ UInt64(triples[triple]!)
        }
        return result
    }
}

func makeDocuments(_ count: Int) -> [[UInt8]] {
    let verbs = ["saw", "found", "didn't see", "heard", "missed", "recorded"]
    let birds = ["wren", "heron", "tern", "finch", "owl", "gull", "kite"]
    let locations = ["café", "HILL", "côte", "bay", "île", "CAFÉ", "valley"]
    var lines: [[UInt8]] = []
    for n in 0..<count {
        let verb = verbs[(n / 5) % verbs.count]
        let site = locations[(n / 3) % locations.count]
        let bird = birds[(n * 3 + n / 13) % birds.count]
        let note = "Team \(n % 31) \(verb) a \(bird) at the \(site). "
        let followUp = "The \(bird) flew over the \(site), then north!"
        lines.append(Array((note + followUp).utf8))
    }
    return lines
}

@inline(never)
func countWords(_ lines: [[UInt8]]) -> UInt64 {
    var index = Concordance()
    for line in lines { index.ingest(line) }
    precondition(index.vocabulary.frequency.reduce(0, +) == index.tokens)
    precondition(index.triples.count > index.pairs.count)
    return index.fingerprint()
}

let documents = makeDocuments(3200)
var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = countWords(documents)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
