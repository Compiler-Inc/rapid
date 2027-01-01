import Darwin

public func enoentCode() -> POSIXErrorCode {
    .ENOENT
}

public func describePosix(_ code: POSIXErrorCode) -> String {
    switch code {
    case .EPERM: return "perm"
    case .ENOENT: return "noent"
    case .EACCES: return "acces"
    case .EINVAL: return "inval"
    default: return "other:\(code.rawValue)"
    }
}

public func roundTripPosix(_ raw: Int32) -> String {
    guard let code = POSIXErrorCode(rawValue: raw) else { return "nil" }
    return "\(describePosix(code))=\(code.rawValue)"
}

public func runPosixChecks() -> String {
    let e = enoentCode()
    let sz = MemoryLayout<POSIXErrorCode>.size
    let optSz = MemoryLayout<POSIXErrorCode?>.size
    let name = String(describing: POSIXErrorCode.self)
    return "\(e.rawValue)|\(describePosix(e))|\(roundTripPosix(1))|\(roundTripPosix(13))|\(roundTripPosix(22))|\(sz),\(optSz)|\(name)"
}
