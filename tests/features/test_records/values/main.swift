import MachO

func words<T>(_ name: String, as type: T.Type) -> [T] {
    let header = UnsafeRawPointer(#dsohandle).assumingMemoryBound(to: mach_header_64.self)
    var size: UInt = 0
    guard let start = getsectiondata(header, "__DATA", name, &size) else { return [] }
    return start.withMemoryRebound(to: T.self, capacity: Int(size) / MemoryLayout<T>.stride) {
        Array(UnsafeBufferPointer(start: $0, count: Int(size) / MemoryLayout<T>.stride))
    }
}

print(one, two, three, minus, Kept.four, mixed, half, made, changes)
print(words("__numbers", as: Int32.self).sorted())
three += 40
changes += 1
print(words("__numbers", as: Int32.self).sorted(), changes)
print(words("__functions", as: (@convention(c) (Int32) -> Int32).self).map { $0(7) }.sorted())
print(named(1), written(2), swift(3), table.0, table.1(5), plain.name, plain.run(6))
