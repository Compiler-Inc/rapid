import Foundation

/// Field type tags shared with swifthydra_v3.c (verified via MemoryLayout in Swift 6.4.4).
///  0: Int (8/8)       4: Int? (9/8)       8: [Int] (8/8)      11: Date (8/8)     14: Date? (9/8)    17: Struct (extra=SHStructDesc*)
///  1: Double (8/8)    5: Double? (9/8)    9: [Double] (8/8)   12: UUID (16/1)    15: UUID? (17/1)   18: Struct? (extra=SHStructDesc*)
///  2: Bool (1/1)      6: Bool? (1/1)     10: [String] (8/8)   13: URL (16/8)     16: URL? (16/8)    19: [Struct] (extra=SHStructDesc*)
///  3: String (16/8)   7: String? (16/8)                                                             20: Enum (1/1, extra=SHEnumDesc*)
///                                                                                                   21: Enum? (1/1, extra=SHEnumDesc*)
///                                                                                                   22: [Enum] (8/8, extra=SHEnumDesc*)
@frozen
public struct SHFieldDesc {
    public var kind: UInt64
    public var offset: Int
    public var name: UnsafePointer<CChar>
    public var key: UnsafePointer<CChar>
    public var extra: UnsafeRawPointer?
}

@frozen
public struct SHStructDesc {
    public var size: Int
    public var stride: Int
    public var alignment: Int
    public var fieldCount: Int
    public var fields: UnsafePointer<SHFieldDesc>
    public var xiMode: Int   /* 0=tag at +size, 1=zero u64 at +xiOff, 2=byte 2 at +xiOff, 3=byte xiLimit at +xiOff */
    public var xiOff: Int
    public var xiLimit: Int
}

@frozen
public struct SHEnumCaseDesc {
    public var intVal: Int
    public var strVal: UnsafePointer<CChar>
}

@frozen
public struct SHEnumDesc {
    public var rawKind: UInt64 /* 0 = Int, 1 = String */
    public var caseCount: Int
    public var cases: UnsafePointer<SHEnumCaseDesc>
}

private struct SHDynamicKey: CodingKey {
    var stringValue: String
    var intValue: Int? { nil }
    init?(stringValue: String) { self.stringValue = stringValue }
    init?(intValue: Int) { nil }
    init(_ s: String) { self.stringValue = s }
}

private struct SHDynamicBox: Codable {
    let raw: UnsafeMutableRawPointer
    let desc: UnsafeRawPointer
    func encode(to encoder: any Encoder) throws {
        try sh_rt_encode(encoder, raw, desc)
    }
    init(from decoder: any Decoder) throws {
        fatalError("unused")
    }
}

private func structIsNil(_ p: UnsafeRawPointer, _ desc: SHStructDesc) -> Bool {
    switch desc.xiMode {
    case 1: return p.advanced(by: desc.xiOff).loadUnaligned(as: UInt64.self) == 0
    case 2: return p.advanced(by: desc.xiOff).assumingMemoryBound(to: UInt8.self).pointee == 2
    case 3: return p.advanced(by: desc.xiOff).assumingMemoryBound(to: UInt8.self).pointee == UInt8(desc.xiLimit)
    default: return p.advanced(by: desc.size).assumingMemoryBound(to: UInt8.self).pointee != 0
    }
}

private func structSetNil(_ p: UnsafeMutableRawPointer, _ desc: SHStructDesc) {
    if desc.size > 0 { p.initializeMemory(as: UInt8.self, repeating: 0, count: desc.size) }
    switch desc.xiMode {
    case 1: break /* already zeroed */
    case 2: p.advanced(by: desc.xiOff).assumingMemoryBound(to: UInt8.self).pointee = 2
    case 3: p.advanced(by: desc.xiOff).assumingMemoryBound(to: UInt8.self).pointee = UInt8(desc.xiLimit)
    default: p.advanced(by: desc.size).assumingMemoryBound(to: UInt8.self).pointee = 1
    }
}

private func structSetSome(_ p: UnsafeMutableRawPointer, _ desc: SHStructDesc) {
    if desc.xiMode == 0 {
        p.advanced(by: desc.size).assumingMemoryBound(to: UInt8.self).pointee = 0
    }
}

private func destroyField(_ p: UnsafeMutableRawPointer, kind: UInt64, extra: UnsafeRawPointer?) {
    switch kind {
    case 3: p.assumingMemoryBound(to: String.self).deinitialize(count: 1)
    case 7: p.assumingMemoryBound(to: String?.self).deinitialize(count: 1)
    case 8: p.assumingMemoryBound(to: [Int].self).deinitialize(count: 1)
    case 9: p.assumingMemoryBound(to: [Double].self).deinitialize(count: 1)
    case 10: p.assumingMemoryBound(to: [String].self).deinitialize(count: 1)
    case 13: p.assumingMemoryBound(to: URL.self).deinitialize(count: 1)
    case 16: p.assumingMemoryBound(to: URL?.self).deinitialize(count: 1)
    case 17:
        sh_vwt_destroy(p, extra!)
    case 18:
        let sd = extra!.assumingMemoryBound(to: SHStructDesc.self).pointee
        if !structIsNil(p, sd) { sh_vwt_destroy(p, extra!) }
    case 19:
        p.assumingMemoryBound(to: [AnyObject].self).deinitialize(count: 1)
    default: break
    }
}

private func initCopyField(_ dst: UnsafeMutableRawPointer, _ src: UnsafeRawPointer, kind: UInt64, extra: UnsafeRawPointer?) {
    switch kind {
    case 0: dst.assumingMemoryBound(to: Int.self).initialize(to: src.assumingMemoryBound(to: Int.self).pointee)
    case 1: dst.assumingMemoryBound(to: Double.self).initialize(to: src.assumingMemoryBound(to: Double.self).pointee)
    case 2: dst.assumingMemoryBound(to: Bool.self).initialize(to: src.assumingMemoryBound(to: Bool.self).pointee)
    case 3: dst.assumingMemoryBound(to: String.self).initialize(to: src.assumingMemoryBound(to: String.self).pointee)
    case 4: dst.assumingMemoryBound(to: Int?.self).initialize(to: src.assumingMemoryBound(to: Int?.self).pointee)
    case 5: dst.assumingMemoryBound(to: Double?.self).initialize(to: src.assumingMemoryBound(to: Double?.self).pointee)
    case 6: dst.assumingMemoryBound(to: Bool?.self).initialize(to: src.assumingMemoryBound(to: Bool?.self).pointee)
    case 7: dst.assumingMemoryBound(to: String?.self).initialize(to: src.assumingMemoryBound(to: String?.self).pointee)
    case 8: dst.assumingMemoryBound(to: [Int].self).initialize(to: src.assumingMemoryBound(to: [Int].self).pointee)
    case 9: dst.assumingMemoryBound(to: [Double].self).initialize(to: src.assumingMemoryBound(to: [Double].self).pointee)
    case 10: dst.assumingMemoryBound(to: [String].self).initialize(to: src.assumingMemoryBound(to: [String].self).pointee)
    case 11: dst.assumingMemoryBound(to: Date.self).initialize(to: src.assumingMemoryBound(to: Date.self).pointee)
    case 12: dst.assumingMemoryBound(to: UUID.self).initialize(to: src.assumingMemoryBound(to: UUID.self).pointee)
    case 13: dst.assumingMemoryBound(to: URL.self).initialize(to: src.assumingMemoryBound(to: URL.self).pointee)
    case 14: dst.assumingMemoryBound(to: Date?.self).initialize(to: src.assumingMemoryBound(to: Date?.self).pointee)
    case 15: dst.assumingMemoryBound(to: UUID?.self).initialize(to: src.assumingMemoryBound(to: UUID?.self).pointee)
    case 16: dst.assumingMemoryBound(to: URL?.self).initialize(to: src.assumingMemoryBound(to: URL?.self).pointee)
    case 17:
        _ = sh_vwt_init_copy(dst, src, extra!)
    case 18:
        let sd = extra!.assumingMemoryBound(to: SHStructDesc.self).pointee
        if structIsNil(src, sd) {
            structSetNil(dst, sd)
        } else {
            _ = sh_vwt_init_copy(dst, src, extra!)
            structSetSome(dst, sd)
        }
    case 20, 21:
        dst.assumingMemoryBound(to: UInt8.self).pointee = src.assumingMemoryBound(to: UInt8.self).pointee
    default: fatalError("Unsupported SHFieldDesc kind \(kind)")
    }
}

private func assignCopyField(_ dst: UnsafeMutableRawPointer, _ src: UnsafeRawPointer, kind: UInt64, extra: UnsafeRawPointer?) {
    switch kind {
    case 0: dst.assumingMemoryBound(to: Int.self).pointee = src.assumingMemoryBound(to: Int.self).pointee
    case 1: dst.assumingMemoryBound(to: Double.self).pointee = src.assumingMemoryBound(to: Double.self).pointee
    case 2: dst.assumingMemoryBound(to: Bool.self).pointee = src.assumingMemoryBound(to: Bool.self).pointee
    case 3: dst.assumingMemoryBound(to: String.self).pointee = src.assumingMemoryBound(to: String.self).pointee
    case 4: dst.assumingMemoryBound(to: Int?.self).pointee = src.assumingMemoryBound(to: Int?.self).pointee
    case 5: dst.assumingMemoryBound(to: Double?.self).pointee = src.assumingMemoryBound(to: Double?.self).pointee
    case 6: dst.assumingMemoryBound(to: Bool?.self).pointee = src.assumingMemoryBound(to: Bool?.self).pointee
    case 7: dst.assumingMemoryBound(to: String?.self).pointee = src.assumingMemoryBound(to: String?.self).pointee
    case 8: dst.assumingMemoryBound(to: [Int].self).pointee = src.assumingMemoryBound(to: [Int].self).pointee
    case 9: dst.assumingMemoryBound(to: [Double].self).pointee = src.assumingMemoryBound(to: [Double].self).pointee
    case 10: dst.assumingMemoryBound(to: [String].self).pointee = src.assumingMemoryBound(to: [String].self).pointee
    case 11: dst.assumingMemoryBound(to: Date.self).pointee = src.assumingMemoryBound(to: Date.self).pointee
    case 12: dst.assumingMemoryBound(to: UUID.self).pointee = src.assumingMemoryBound(to: UUID.self).pointee
    case 13: dst.assumingMemoryBound(to: URL.self).pointee = src.assumingMemoryBound(to: URL.self).pointee
    case 14: dst.assumingMemoryBound(to: Date?.self).pointee = src.assumingMemoryBound(to: Date?.self).pointee
    case 15: dst.assumingMemoryBound(to: UUID?.self).pointee = src.assumingMemoryBound(to: UUID?.self).pointee
    case 16: dst.assumingMemoryBound(to: URL?.self).pointee = src.assumingMemoryBound(to: URL?.self).pointee
    case 17:
        _ = sh_vwt_assign_copy(dst, src, extra!)
    case 18:
        let sd = extra!.assumingMemoryBound(to: SHStructDesc.self).pointee
        let oldNil = structIsNil(dst, sd)
        let newNil = structIsNil(src, sd)
        if !oldNil && !newNil {
            _ = sh_vwt_assign_copy(dst, src, extra!)
        } else if !oldNil && newNil {
            sh_vwt_destroy(dst, extra!)
            structSetNil(dst, sd)
        } else if oldNil && !newNil {
            _ = sh_vwt_init_copy(dst, src, extra!)
            structSetSome(dst, sd)
        }
    case 20, 21:
        dst.assumingMemoryBound(to: UInt8.self).pointee = src.assumingMemoryBound(to: UInt8.self).pointee
    default: fatalError("Unsupported SHFieldDesc kind \(kind)")
    }
}

@_cdecl("sh_vwt_destroy")
public func sh_vwt_destroy(_ val: UnsafeMutableRawPointer, _ descPtr: UnsafeRawPointer) {
    let desc = descPtr.assumingMemoryBound(to: SHStructDesc.self).pointee
    for i in 0..<desc.fieldCount {
        let f = desc.fields[i]
        destroyField(val.advanced(by: f.offset), kind: f.kind, extra: f.extra)
    }
}

@_cdecl("sh_vwt_init_copy")
public func sh_vwt_init_copy(_ dst: UnsafeMutableRawPointer, _ src: UnsafeRawPointer, _ descPtr: UnsafeRawPointer) -> UnsafeMutableRawPointer {
    let desc = descPtr.assumingMemoryBound(to: SHStructDesc.self).pointee
    for i in 0..<desc.fieldCount {
        let f = desc.fields[i]
        initCopyField(dst.advanced(by: f.offset), src.advanced(by: f.offset), kind: f.kind, extra: f.extra)
    }
    return dst
}

@_cdecl("sh_vwt_assign_copy")
public func sh_vwt_assign_copy(_ dst: UnsafeMutableRawPointer, _ src: UnsafeRawPointer, _ descPtr: UnsafeRawPointer) -> UnsafeMutableRawPointer {
    let desc = descPtr.assumingMemoryBound(to: SHStructDesc.self).pointee
    for i in 0..<desc.fieldCount {
        let f = desc.fields[i]
        assignCopyField(dst.advanced(by: f.offset), src.advanced(by: f.offset), kind: f.kind, extra: f.extra)
    }
    return dst
}

@_cdecl("sh_vwt_assign_take")
public func sh_vwt_assign_take(_ dst: UnsafeMutableRawPointer, _ src: UnsafeRawPointer, _ descPtr: UnsafeRawPointer) -> UnsafeMutableRawPointer {
    let desc = descPtr.assumingMemoryBound(to: SHStructDesc.self).pointee
    if dst != UnsafeMutableRawPointer(mutating: src) {
        sh_vwt_destroy(dst, descPtr)
        if desc.size > 0 { dst.copyMemory(from: src, byteCount: desc.size) }
    }
    return dst
}

@_cdecl("sh_vwt_init_buf_copy")
public func sh_vwt_init_buf_copy(_ dstBuf: UnsafeMutableRawPointer, _ srcBuf: UnsafeRawPointer, _ descPtr: UnsafeRawPointer) -> UnsafeMutableRawPointer {
    return sh_vwt_init_copy(dstBuf, srcBuf, descPtr)
}

@_cdecl("sh_vwt_init_copy_opt")
public func sh_vwt_init_copy_opt(_ dst: UnsafeMutableRawPointer, _ src: UnsafeRawPointer, _ descPtr: UnsafeRawPointer) -> UnsafeMutableRawPointer {
    let sd = descPtr.assumingMemoryBound(to: SHStructDesc.self).pointee
    if structIsNil(src, sd) {
        structSetNil(dst, sd)
    } else {
        _ = sh_vwt_init_copy(dst, src, descPtr)
        structSetSome(dst, sd)
    }
    return dst
}

@_cdecl("sh_vwt_get_enum_tag")
public func sh_vwt_get_enum_tag(_ val: UnsafeRawPointer, _ emptyCases: UInt32, _ descPtr: UnsafeRawPointer) -> UInt32 {
    if emptyCases == 0 { return 0 }
    let desc = descPtr.assumingMemoryBound(to: SHStructDesc.self).pointee
    if emptyCases == 1 && desc.xiMode != 0 {
        return structIsNil(val, desc) ? 1 : 0
    }
    if desc.xiMode == 1 {
        let v = val.advanced(by: desc.xiOff).loadUnaligned(as: UInt64.self)
        if v == 0 || v < UInt64(min(emptyCases, 0x7fffffff)) {
            return v == 0 ? 1 : UInt32(v + 1)
        }
        return 0
    }
    let tagPtr = val.advanced(by: desc.size)
    if emptyCases <= 255 { return UInt32(tagPtr.assumingMemoryBound(to: UInt8.self).pointee) }
    else if emptyCases <= 65535 { return UInt32(tagPtr.loadUnaligned(as: UInt16.self)) }
    else { return tagPtr.loadUnaligned(as: UInt32.self) }
}

@_cdecl("sh_vwt_store_enum_tag")
public func sh_vwt_store_enum_tag(_ val: UnsafeMutableRawPointer, _ whichCase: UInt32, _ emptyCases: UInt32, _ descPtr: UnsafeRawPointer) {
    if emptyCases == 0 { return }
    let desc = descPtr.assumingMemoryBound(to: SHStructDesc.self).pointee
    if emptyCases == 1 && desc.xiMode != 0 {
        if whichCase == 1 { structSetNil(val, desc) }
        return
    }
    let tagPtr = val.advanced(by: desc.size)
    if emptyCases <= 255 { tagPtr.assumingMemoryBound(to: UInt8.self).pointee = UInt8(truncatingIfNeeded: whichCase) }
    else if emptyCases <= 65535 { tagPtr.storeBytes(of: UInt16(truncatingIfNeeded: whichCase), as: UInt16.self) }
    else { tagPtr.storeBytes(of: whichCase, as: UInt32.self) }
}

@_cdecl("sh_rt_equal")
public func sh_rt_equal(_ lhs: UnsafeRawPointer, _ rhs: UnsafeRawPointer, _ descPtr: UnsafeRawPointer) -> Bool {
    let desc = descPtr.assumingMemoryBound(to: SHStructDesc.self).pointee
    for i in 0..<desc.fieldCount {
        let f = desc.fields[i]
        let a = lhs.advanced(by: f.offset)
        let b = rhs.advanced(by: f.offset)
        let eq: Bool
        switch f.kind {
        case 0: eq = a.assumingMemoryBound(to: Int.self).pointee == b.assumingMemoryBound(to: Int.self).pointee
        case 1: eq = a.assumingMemoryBound(to: Double.self).pointee == b.assumingMemoryBound(to: Double.self).pointee
        case 2: eq = a.assumingMemoryBound(to: Bool.self).pointee == b.assumingMemoryBound(to: Bool.self).pointee
        case 3: eq = a.assumingMemoryBound(to: String.self).pointee == b.assumingMemoryBound(to: String.self).pointee
        case 4: eq = a.assumingMemoryBound(to: Int?.self).pointee == b.assumingMemoryBound(to: Int?.self).pointee
        case 5: eq = a.assumingMemoryBound(to: Double?.self).pointee == b.assumingMemoryBound(to: Double?.self).pointee
        case 6: eq = a.assumingMemoryBound(to: Bool?.self).pointee == b.assumingMemoryBound(to: Bool?.self).pointee
        case 7: eq = a.assumingMemoryBound(to: String?.self).pointee == b.assumingMemoryBound(to: String?.self).pointee
        case 8: eq = a.assumingMemoryBound(to: [Int].self).pointee == b.assumingMemoryBound(to: [Int].self).pointee
        case 9: eq = a.assumingMemoryBound(to: [Double].self).pointee == b.assumingMemoryBound(to: [Double].self).pointee
        case 10: eq = a.assumingMemoryBound(to: [String].self).pointee == b.assumingMemoryBound(to: [String].self).pointee
        case 11: eq = a.assumingMemoryBound(to: Date.self).pointee == b.assumingMemoryBound(to: Date.self).pointee
        case 12: eq = a.assumingMemoryBound(to: UUID.self).pointee == b.assumingMemoryBound(to: UUID.self).pointee
        case 13: eq = a.assumingMemoryBound(to: URL.self).pointee == b.assumingMemoryBound(to: URL.self).pointee
        case 14: eq = a.assumingMemoryBound(to: Date?.self).pointee == b.assumingMemoryBound(to: Date?.self).pointee
        case 15: eq = a.assumingMemoryBound(to: UUID?.self).pointee == b.assumingMemoryBound(to: UUID?.self).pointee
        case 16: eq = a.assumingMemoryBound(to: URL?.self).pointee == b.assumingMemoryBound(to: URL?.self).pointee
        case 17: eq = sh_rt_equal(a, b, f.extra!)
        case 18:
            let sd = f.extra!.assumingMemoryBound(to: SHStructDesc.self).pointee
            let an = structIsNil(a, sd); let bn = structIsNil(b, sd)
            if an != bn { return false }
            eq = an || sh_rt_equal(a, b, f.extra!)
        case 20, 21: eq = a.assumingMemoryBound(to: UInt8.self).pointee == b.assumingMemoryBound(to: UInt8.self).pointee
        default: fatalError("Unsupported SHFieldDesc kind \(f.kind)")
        }
        if !eq { return false }
    }
    return true
}

@_cdecl("sh_rt_hash_into")
public func sh_rt_hash_into(_ val: UnsafeRawPointer, _ hasherPtr: UnsafeMutableRawPointer, _ descPtr: UnsafeRawPointer) {
    let desc = descPtr.assumingMemoryBound(to: SHStructDesc.self).pointee
    let hasher = hasherPtr.assumingMemoryBound(to: Hasher.self)
    for i in 0..<desc.fieldCount {
        let f = desc.fields[i]
        let p = val.advanced(by: f.offset)
        switch f.kind {
        case 0: hasher.pointee.combine(p.assumingMemoryBound(to: Int.self).pointee)
        case 1: hasher.pointee.combine(p.assumingMemoryBound(to: Double.self).pointee)
        case 2: hasher.pointee.combine(p.assumingMemoryBound(to: Bool.self).pointee)
        case 3: hasher.pointee.combine(p.assumingMemoryBound(to: String.self).pointee)
        case 4: hasher.pointee.combine(p.assumingMemoryBound(to: Int?.self).pointee)
        case 5: hasher.pointee.combine(p.assumingMemoryBound(to: Double?.self).pointee)
        case 6: hasher.pointee.combine(p.assumingMemoryBound(to: Bool?.self).pointee)
        case 7: hasher.pointee.combine(p.assumingMemoryBound(to: String?.self).pointee)
        case 8: hasher.pointee.combine(p.assumingMemoryBound(to: [Int].self).pointee)
        case 9: hasher.pointee.combine(p.assumingMemoryBound(to: [Double].self).pointee)
        case 10: hasher.pointee.combine(p.assumingMemoryBound(to: [String].self).pointee)
        case 11: hasher.pointee.combine(p.assumingMemoryBound(to: Date.self).pointee)
        case 12: hasher.pointee.combine(p.assumingMemoryBound(to: UUID.self).pointee)
        case 13: hasher.pointee.combine(p.assumingMemoryBound(to: URL.self).pointee)
        case 14: hasher.pointee.combine(p.assumingMemoryBound(to: Date?.self).pointee)
        case 15: hasher.pointee.combine(p.assumingMemoryBound(to: UUID?.self).pointee)
        case 16: hasher.pointee.combine(p.assumingMemoryBound(to: URL?.self).pointee)
        case 17: sh_rt_hash_into(p, hasherPtr, f.extra!)
        case 18:
            let sd = f.extra!.assumingMemoryBound(to: SHStructDesc.self).pointee
            if structIsNil(p, sd) { hasher.pointee.combine(0 as UInt8) }
            else { hasher.pointee.combine(1 as UInt8); sh_rt_hash_into(p, hasherPtr, f.extra!) }
        case 20, 21: hasher.pointee.combine(p.assumingMemoryBound(to: UInt8.self).pointee)
        default: fatalError("Unsupported SHFieldDesc kind \(f.kind)")
        }
    }
}

@_cdecl("sh_rt_hash_value")
public func sh_rt_hash_value(_ val: UnsafeRawPointer, _ descPtr: UnsafeRawPointer) -> Int {
    var hasher = Hasher()
    sh_rt_hash_into(val, &hasher, descPtr)
    return hasher.finalize()
}

private struct SHNestedEncodable: Encodable {
    let ptr: UnsafeRawPointer
    let desc: UnsafeRawPointer
    func encode(to encoder: any Encoder) throws {
        try sh_rt_encode(encoder, ptr, desc)
    }
}

@_silgen_name("sh_rt_encode")
public func sh_rt_encode(_ encoder: any Encoder, _ selfPtr: UnsafeRawPointer, _ descPtr: UnsafeRawPointer) throws {
    let desc = descPtr.assumingMemoryBound(to: SHStructDesc.self).pointee
    var c = encoder.container(keyedBy: SHDynamicKey.self)
    for i in 0..<desc.fieldCount {
        let f = desc.fields[i]
        let k = SHDynamicKey(String(cString: f.key))
        let p = selfPtr.advanced(by: f.offset)
        switch f.kind {
        case 0: try c.encode(p.assumingMemoryBound(to: Int.self).pointee, forKey: k)
        case 1: try c.encode(p.assumingMemoryBound(to: Double.self).pointee, forKey: k)
        case 2: try c.encode(p.assumingMemoryBound(to: Bool.self).pointee, forKey: k)
        case 3: try c.encode(p.assumingMemoryBound(to: String.self).pointee, forKey: k)
        case 4: try c.encodeIfPresent(p.assumingMemoryBound(to: Int?.self).pointee, forKey: k)
        case 5: try c.encodeIfPresent(p.assumingMemoryBound(to: Double?.self).pointee, forKey: k)
        case 6: try c.encodeIfPresent(p.assumingMemoryBound(to: Bool?.self).pointee, forKey: k)
        case 7: try c.encodeIfPresent(p.assumingMemoryBound(to: String?.self).pointee, forKey: k)
        case 8: try c.encode(p.assumingMemoryBound(to: [Int].self).pointee, forKey: k)
        case 9: try c.encode(p.assumingMemoryBound(to: [Double].self).pointee, forKey: k)
        case 10: try c.encode(p.assumingMemoryBound(to: [String].self).pointee, forKey: k)
        case 11: try c.encode(p.assumingMemoryBound(to: Date.self).pointee, forKey: k)
        case 12: try c.encode(p.assumingMemoryBound(to: UUID.self).pointee, forKey: k)
        case 13: try c.encode(p.assumingMemoryBound(to: URL.self).pointee, forKey: k)
        case 14: try c.encodeIfPresent(p.assumingMemoryBound(to: Date?.self).pointee, forKey: k)
        case 15: try c.encodeIfPresent(p.assumingMemoryBound(to: UUID?.self).pointee, forKey: k)
        case 16: try c.encodeIfPresent(p.assumingMemoryBound(to: URL?.self).pointee, forKey: k)
        case 17: try c.encode(SHNestedEncodable(ptr: p, desc: f.extra!), forKey: k)
        case 18:
            let sd = f.extra!.assumingMemoryBound(to: SHStructDesc.self).pointee
            if !structIsNil(p, sd) { try c.encode(SHNestedEncodable(ptr: p, desc: f.extra!), forKey: k) }
        case 20:
            let ed = f.extra!.assumingMemoryBound(to: SHEnumDesc.self).pointee
            let tag = Int(p.assumingMemoryBound(to: UInt8.self).pointee)
            if ed.rawKind == 0 { try c.encode(ed.cases[tag].intVal, forKey: k) }
            else { try c.encode(String(cString: ed.cases[tag].strVal), forKey: k) }
        case 21:
            let ed = f.extra!.assumingMemoryBound(to: SHEnumDesc.self).pointee
            let tag = Int(p.assumingMemoryBound(to: UInt8.self).pointee)
            if tag < ed.caseCount {
                if ed.rawKind == 0 { try c.encode(ed.cases[tag].intVal, forKey: k) }
                else { try c.encode(String(cString: ed.cases[tag].strVal), forKey: k) }
            }
        default: fatalError("Unsupported SHFieldDesc kind \(f.kind)")
        }
    }
}

private struct SHNestedDecodable: Decodable {
    let dest: UnsafeMutableRawPointer
    let desc: UnsafeRawPointer
    init(from decoder: any Decoder) throws {
        // Not used directly; superDecoder is used for nested structs
        fatalError("use superDecoder")
    }
}

@_silgen_name("sh_rt_decode")
public func sh_rt_decode(_ decoder: any Decoder, _ outPtr: UnsafeMutableRawPointer, _ descPtr: UnsafeRawPointer) throws {
    let desc = descPtr.assumingMemoryBound(to: SHStructDesc.self).pointee
    let c = try decoder.container(keyedBy: SHDynamicKey.self)
    var initialized = 0
    do {
        for i in 0..<desc.fieldCount {
            let f = desc.fields[i]
            let k = SHDynamicKey(String(cString: f.key))
            let p = outPtr.advanced(by: f.offset)
            switch f.kind {
            case 0: p.assumingMemoryBound(to: Int.self).initialize(to: try c.decode(Int.self, forKey: k))
            case 1: p.assumingMemoryBound(to: Double.self).initialize(to: try c.decode(Double.self, forKey: k))
            case 2: p.assumingMemoryBound(to: Bool.self).initialize(to: try c.decode(Bool.self, forKey: k))
            case 3: p.assumingMemoryBound(to: String.self).initialize(to: try c.decode(String.self, forKey: k))
            case 4: p.assumingMemoryBound(to: Int?.self).initialize(to: try c.decodeIfPresent(Int.self, forKey: k))
            case 5: p.assumingMemoryBound(to: Double?.self).initialize(to: try c.decodeIfPresent(Double.self, forKey: k))
            case 6: p.assumingMemoryBound(to: Bool?.self).initialize(to: try c.decodeIfPresent(Bool.self, forKey: k))
            case 7: p.assumingMemoryBound(to: String?.self).initialize(to: try c.decodeIfPresent(String.self, forKey: k))
            case 8: p.assumingMemoryBound(to: [Int].self).initialize(to: try c.decode([Int].self, forKey: k))
            case 9: p.assumingMemoryBound(to: [Double].self).initialize(to: try c.decode([Double].self, forKey: k))
            case 10: p.assumingMemoryBound(to: [String].self).initialize(to: try c.decode([String].self, forKey: k))
            case 11: p.assumingMemoryBound(to: Date.self).initialize(to: try c.decode(Date.self, forKey: k))
            case 12: p.assumingMemoryBound(to: UUID.self).initialize(to: try c.decode(UUID.self, forKey: k))
            case 13: p.assumingMemoryBound(to: URL.self).initialize(to: try c.decode(URL.self, forKey: k))
            case 14: p.assumingMemoryBound(to: Date?.self).initialize(to: try c.decodeIfPresent(Date.self, forKey: k))
            case 15: p.assumingMemoryBound(to: UUID?.self).initialize(to: try c.decodeIfPresent(UUID.self, forKey: k))
            case 16: p.assumingMemoryBound(to: URL?.self).initialize(to: try c.decodeIfPresent(URL.self, forKey: k))
            case 17:
                let sub = try c.superDecoder(forKey: k)
                try sh_rt_decode(sub, p, f.extra!)
            case 18:
                let sd = f.extra!.assumingMemoryBound(to: SHStructDesc.self).pointee
                if try !c.contains(k) || c.decodeNil(forKey: k) {
                    structSetNil(p, sd)
                } else {
                    let sub = try c.superDecoder(forKey: k)
                    try sh_rt_decode(sub, p, f.extra!)
                    structSetSome(p, sd)
                }
            case 20:
                let ed = f.extra!.assumingMemoryBound(to: SHEnumDesc.self).pointee
                let tag: UInt8
                if ed.rawKind == 0 {
                    let v = try c.decode(Int.self, forKey: k)
                    guard let t = sh_enum_find_int(v, f.extra!) else {
                        throw DecodingError.dataCorruptedError(forKey: k, in: c, debugDescription: "Invalid raw value \(v)")
                    }
                    tag = t
                } else {
                    let v = try c.decode(String.self, forKey: k)
                    guard let t = sh_enum_find_str(v, f.extra!) else {
                        throw DecodingError.dataCorruptedError(forKey: k, in: c, debugDescription: "Invalid raw value \(v)")
                    }
                    tag = t
                }
                p.assumingMemoryBound(to: UInt8.self).pointee = tag
            case 21:
                let ed = f.extra!.assumingMemoryBound(to: SHEnumDesc.self).pointee
                if try !c.contains(k) || c.decodeNil(forKey: k) {
                    p.assumingMemoryBound(to: UInt8.self).pointee = UInt8(ed.caseCount)
                } else if ed.rawKind == 0 {
                    let v = try c.decode(Int.self, forKey: k)
                    guard let t = sh_enum_find_int(v, f.extra!) else {
                        throw DecodingError.dataCorruptedError(forKey: k, in: c, debugDescription: "Invalid raw value \(v)")
                    }
                    p.assumingMemoryBound(to: UInt8.self).pointee = t
                } else {
                    let v = try c.decode(String.self, forKey: k)
                    guard let t = sh_enum_find_str(v, f.extra!) else {
                        throw DecodingError.dataCorruptedError(forKey: k, in: c, debugDescription: "Invalid raw value \(v)")
                    }
                    p.assumingMemoryBound(to: UInt8.self).pointee = t
                }
            default: fatalError("Unsupported SHFieldDesc kind \(f.kind)")
            }
            initialized += 1
        }
    } catch {
        for j in 0..<initialized {
            let f = desc.fields[j]
            destroyField(outPtr.advanced(by: f.offset), kind: f.kind, extra: f.extra)
        }
        throw error
    }
}

/* ---------- Enum Runtime Helpers ---------- */
private func sh_enum_find_int(_ v: Int, _ descPtr: UnsafeRawPointer) -> UInt8? {
    let ed = descPtr.assumingMemoryBound(to: SHEnumDesc.self).pointee
    for i in 0..<ed.caseCount { if ed.cases[i].intVal == v { return UInt8(i) } }
    return nil
}
private func sh_enum_find_str(_ v: String, _ descPtr: UnsafeRawPointer) -> UInt8? {
    let ed = descPtr.assumingMemoryBound(to: SHEnumDesc.self).pointee
    for i in 0..<ed.caseCount { if String(cString: ed.cases[i].strVal) == v { return UInt8(i) } }
    return nil
}

@_cdecl("sh_enum_raw_int")
public func sh_enum_raw_int(_ tag: UInt8, _ descPtr: UnsafeRawPointer) -> Int {
    let ed = descPtr.assumingMemoryBound(to: SHEnumDesc.self).pointee
    return ed.cases[Int(tag)].intVal
}

@_silgen_name("sh_enum_raw_str")
public func sh_enum_raw_str(_ tag: UInt8, _ descPtr: UnsafeRawPointer) -> String {
    let ed = descPtr.assumingMemoryBound(to: SHEnumDesc.self).pointee
    return String(cString: ed.cases[Int(tag)].strVal)
}

@_cdecl("sh_enum_init_int")
public func sh_enum_init_int(_ v: Int, _ descPtr: UnsafeRawPointer) -> UInt8 {
    let ed = descPtr.assumingMemoryBound(to: SHEnumDesc.self).pointee
    return sh_enum_find_int(v, descPtr) ?? UInt8(ed.caseCount)
}

@_silgen_name("sh_enum_init_str")
public func sh_enum_init_str(_ v: String, _ descPtr: UnsafeRawPointer) -> UInt8 {
    let ed = descPtr.assumingMemoryBound(to: SHEnumDesc.self).pointee
    return sh_enum_find_str(v, descPtr) ?? UInt8(ed.caseCount)
}

@_cdecl("sh_enum_hash_into")
public func sh_enum_hash_into(_ tag: UInt8, _ hasherPtr: UnsafeMutableRawPointer) {
    hasherPtr.assumingMemoryBound(to: Hasher.self).pointee.combine(tag)
}

@_cdecl("sh_enum_hash_value")
public func sh_enum_hash_value(_ tag: UInt8) -> Int {
    var hasher = Hasher(); hasher.combine(tag); return hasher.finalize()
}

@_silgen_name("sh_enum_encode")
public func sh_enum_encode(_ encoder: any Encoder, _ tag: UInt8, _ descPtr: UnsafeRawPointer) throws {
    let ed = descPtr.assumingMemoryBound(to: SHEnumDesc.self).pointee
    var c = encoder.singleValueContainer()
    if ed.rawKind == 0 { try c.encode(ed.cases[Int(tag)].intVal) }
    else { try c.encode(String(cString: ed.cases[Int(tag)].strVal)) }
}

@_silgen_name("sh_enum_decode")
public func sh_enum_decode(_ decoder: any Decoder, _ descPtr: UnsafeRawPointer) throws -> UInt8 {
    let c = try decoder.singleValueContainer()
    let ed = descPtr.assumingMemoryBound(to: SHEnumDesc.self).pointee
    if ed.rawKind == 0 {
        let v = try c.decode(Int.self)
        guard let t = sh_enum_find_int(v, descPtr) else {
            throw DecodingError.dataCorruptedError(in: c, debugDescription: "Invalid raw value \(v)")
        }
        return t
    } else {
        let v = try c.decode(String.self)
        guard let t = sh_enum_find_str(v, descPtr) else {
            throw DecodingError.dataCorruptedError(in: c, debugDescription: "Invalid raw value \(v)")
        }
        return t
    }
}

@_silgen_name("sh_enum_all_cases")
public func sh_enum_all_cases(_ descPtr: UnsafeRawPointer) -> [UInt8] {
    let ed = descPtr.assumingMemoryBound(to: SHEnumDesc.self).pointee
    return (0..<ed.caseCount).map { UInt8($0) }
}
