func total<each T>(_ v: repeat each T) -> Int { var n = 0; repeat (n += MemoryLayout.size(ofValue: each v)); return n }
@main struct M { static func main() { print(total(1, UInt8(2))) } }
