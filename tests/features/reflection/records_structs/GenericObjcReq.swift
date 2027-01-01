import Foundation
@objc protocol OP48 { func q() }; final class K48: NSObject, OP48 { func q() {} }; struct Ob48<T: OP48> { var n = 1; var t: T }
func valuesGenericObjcReq() -> [Any] { [Ob48(t: K48()).n] }
func typesGenericObjcReq() -> [Any.Type] { [Ob48<K48>.self] }
