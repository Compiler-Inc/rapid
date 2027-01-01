import Foundation

/// Calls of such methods.
func calls() throws {
    let real = FileHandle(forReadingAtPath: "/dev/null")!
    print(code { print(try real.offset(), try real.readToEnd()?.count ?? -1, try real.read(upToCount: 4)?.count ?? -1) }, code { try real.write(contentsOf: Data([1])) }, code { try real.close() }, code { try real.close() }, code { _ = try real.offset() })
    let data = try PropertyListSerialization.data(fromPropertyList: ["a": [1, 2], "b": "c"], format: .binary, options: 0)
    var format = PropertyListSerialization.PropertyListFormat.xml
    let back = try PropertyListSerialization.propertyList(from: data, options: [], format: &format) as! [String: Any]
    print(back.keys.sorted(), format == .binary)
    print(code { _ = try PropertyListSerialization.propertyList(from: Data([1, 2, 3]), format: nil) })
    print(code { _ = try FileWrapper(url: URL(fileURLWithPath: "/none/x"), options: []) })
    print(code { try (URL(fileURLWithPath: "/none/x") as NSURL).setResourceValue(true, forKey: .isHiddenKey) })
    var v: AnyObject?; try (URL(fileURLWithPath: "/usr") as NSURL).getResourceValue(&v, forKey: .nameKey); print(v as? String ?? "-")
    let p = Process(); p.executableURL = URL(fileURLWithPath: "/none/prog"); print(code { try p.run() })
}
