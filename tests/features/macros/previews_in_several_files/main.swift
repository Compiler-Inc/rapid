import AppKit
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

/// Runs the body of a preview that makes a view or its controller, and says what came out.
@MainActor func drawn(_ part: Any) -> String? {
    let type = _typeName(Swift.type(of: part))
    if type == "@Swift.MainActor () -> __C.NSView" { return named(run(part, NSView.self)) }
    if type == "@Swift.MainActor () -> __C.NSViewController" { return named(run(part, NSViewController.self).view) }
    for child in Mirror(reflecting: part).children {
        if let found = drawn(child.value) { return found }
    }
    return nil
}

/// A function that a mirror hands out is no function for `as?`, but it has the form of one that returns any `Made`.
@MainActor func run<Made>(_ body: Any, _: Made.Type) -> Made {
    func call<Body>(_ body: Body) -> Made { unsafeBitCast(body, to: (@MainActor () -> Made).self)() }
    return _openExistential(body, do: call)
}

@MainActor func named(_ view: NSView) -> String {
    "\((view as? Dial)?.name ?? "?") \(view.isHidden)"
}

for preview in registered() {
    guard let made = try? preview.makePreview() else { continue }
    print(preview.fileID.drop { $0 != "/" }, preview.line, preview.column, made)
    print(drawn(made) ?? "a page")
}
print(turns)
