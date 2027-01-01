import MachO

let header = UnsafeRawPointer(#dsohandle).assumingMemoryBound(to: mach_header_64.self)
var size: UInt = 0
let start = getsectiondata(header, "__DATA_CONST", "__marks", &size)
let count = Int(size) / MemoryLayout<Record>.stride
print("records:", count)
start?.withMemoryRebound(to: Record.self, capacity: count) { records in
    for record in UnsafeBufferPointer(start: records, count: count).sorted(by: { $0.context < $1.context }) {
        var out = 0, wanted = 21
        let done = record.read(&out, &wanted, nil, 0)
        print(String(record.kind, radix: 16), record.context, done, out)
    }
}
