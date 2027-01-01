// Types whose names and metadata the functions of uses.swift ask for. Run by ../fields/run.sh with SUITE=tests/one/names.
import Foundation
public protocol P {}
public class K { public init() {} }
public class Base { public init() {} }
public struct G<T> { public init() {} }
extension G where T: Hashable { public struct Con {} ; public class CC { public struct D {} } }
extension G where T == Int { public struct IO {} }
public struct C1<T: Comparable> {}
extension C1 where T == Int { public struct In {} }
extension C1 where T: BinaryInteger { public struct Bi {} }
public struct D1<A, B: Hashable> {}
extension D1 where A: Equatable { public struct Ae {} }
public protocol P9 { associatedtype E }
public struct S9: P9 { public typealias E = Int }
public struct OutG<T, U> {}
extension OutG where U: Sequence, U.Element == Int { public struct Ex2<W> {} }
extension OutG where T: P9, U: P9, U.E == T.E { public struct Mem {} }
public struct Box<T> { public init() {} }
public struct Va<each T> { public init() {} }
public class Q<T> { public init() {} }
public typealias GP = (any P).Type
public typealias GPP = P.Protocol
public typealias GM = any P.Type
