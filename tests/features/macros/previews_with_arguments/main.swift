import DeveloperToolsSupport
import MachO

/// Every type of the program that says it is a preview, in the order in which they stand in the file.
@MainActor func registered() -> [any PreviewRegistry.Type] {
    var size: UInt = 0
    let raw = UnsafeRawPointer(_dyld_get_image_header(0)!).assumingMemoryBound(to: mach_header_64.self)
    guard let section = getsectiondata(raw, "__TEXT", "__swift5_types", &size) else { return [] }
    let entries = UnsafeRawPointer(section)
    var found: [any PreviewRegistry.Type] = []
    for at in stride(from: 0, to: Int(size), by: 4) {
        let relative = Int(entries.load(fromByteOffset: at, as: Int32.self))
        if relative & 1 != 0 { continue }
        let type = entries + at + relative
        let flags = type.load(as: UInt32.self)
        if flags & 0x1f != 17 || flags & 0x80 != 0 { continue }
        let access = type + 12 + Int(type.load(fromByteOffset: 12, as: Int32.self))
        typealias Access = @convention(c) (Int) -> UnsafeRawPointer
        let metadata = unsafeBitCast(access, to: Access.self)(0)
        if let one = unsafeBitCast(metadata, to: Any.Type.self) as? any PreviewRegistry.Type { found.append(one) }
    }
    return found.sorted { ($0.fileID, $0.line) < ($1.fileID, $1.line) }
}

for preview in registered() {
    guard let made = try? preview.makePreview() else { continue }
    print(preview.fileID.drop { $0 != "/" }, preview.line, preview.column, made)
}
