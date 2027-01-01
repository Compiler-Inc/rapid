import Darwin

let names = sys_signame
print(names.1 != nil, names.2 != nil)
let count = withUnsafeBytes(of: sys_signame) { bytes in
    bytes.count / MemoryLayout<UnsafePointer<CChar>?>.stride
}
print(count > Int(SIGTERM))
