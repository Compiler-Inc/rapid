open class V0 { package func a() {}; package func b() {}; public func c() {}; func d() {}; @usableFromInline func e() {}; package func f() {}; package func g() {}; package func h() {}; public init() {} }
class W1: V0 { override func a() {}; package override func b() {}; override func c() {}; override func d() {}; override func e() {} }
package class W2: V0 { package override func a() {}; package override func b() {}; package override func c() {} ; package override func d() {} }
class W3: W1 { override func a() {}; override func b() {}; override func f() {} }
public class W4: V0 { override package func a() {}; public override func b() {}; public override func f() {}; override public func d() {} }
package class X0 { func a() {}; package func b() {}; init() {}; package var v = 1; private func p() {} ; fileprivate func q() {} }
class X1: X0 { override func a() {}; override func b() {}; override var v: Int { get { 1 } set {} } }
package class X2: X0 { package override func a() {}; override package func b() {}; override package var v: Int { get { 1 } set {} } }
private class X3: X0 { override func a() {}; override func b() {}; override func q() {} }
fileprivate class X4: X3 { override func a() {}; override func q() {} }
class Y0 { package func a() {}; public func b() {}; open func c() {}; func d() {} }
class Y1: Y0 { override package func a() {}; override func b() {}; override public func d() {} }
class Y2: Y1 { override func a() {}; override func d() {} }
public class Z0 { private(set) public var a: Int { get { 1 } set {} }; package var b: Int { get { 1 } set {} }; internal(set) package var c = 1 }
class Z1: Z0 { override var a: Int { get { 1 } set {} }; override var b: Int { get { 1 } set {} }; override var c: Int { get { 1 } set {} } }
