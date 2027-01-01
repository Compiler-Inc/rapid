import Foundation

struct BoxedErr: Error {}

func checkQualifiedTypeOf(_ err: Error) -> (Bool, Bool, Bool) {
    let isNS = Swift.type(of: err) is NSError.Type
    let meta = Swift.type(of: err)
    let value = 42
    return (isNS, meta == Swift.type(of: err), Swift.type(of: value) == Int.self)
}
