import Foundation

extension HostBox.NestedItem {
    func doubled() -> Int { itemValue() * 2 }
}

extension HostBox.NestedProto {
    func tripled() -> Int { protoScore() * 3 }
}

final class SampleConformer: NSObject, HostBox.NestedProto {
    func protoScore() -> Int { 4 }
}

extension SampleError {
    static var domainName: String { errorDomain }
}

extension HostBox.NestedError {
    static var deniedRaw: Int { denied.rawValue }
}

extension SampleCFKey {
    var matchesFirst: Bool { self == .first }
}

func run() {
    let item = HostBox.NestedItem()
    let conf: any HostBox.NestedProto = SampleConformer()
    print(item.doubled(), conf.tripled())

    let src = ErrorSource()
    let code: SampleError.Code = src.currentCode()
    print(code == .invalid, SampleError.missing.rawValue, SampleError.domainName)
    print(HostBox.NestedError.deniedRaw)

    let mode: SampleCFEnum = .active
    let opts: SampleCFOptions = [.read, .write]
    let wrapped: SampleIntWrap = .one
    let key: SampleCFKey = .first
    print(mode.rawValue, opts.contains(.read), wrapped.rawValue, key.matchesFirst)
}
