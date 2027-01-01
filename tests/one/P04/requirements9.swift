public protocol P { func f(); func g(); @available(iOS 99, *) func h(); func i() }
extension P { @available(iOS 99, *) public func f() {}; public func g() {}; @available(iOS 99, *) public func h() {} }
@available(iOS 99, *) extension P { public func i() {} }
