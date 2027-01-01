class L0 { lazy var lz = 1; private lazy var plz = 2; var obs: Int = 1 { willSet {} didSet {} }; static let sl = 1; class var cv: Int { get { 1 } set {} }; final lazy var flz = 3; private(set) lazy var ps = 4; fileprivate(set) var fs = 1; subscript<T>(t: T) -> Int { 1 }; subscript(i: Int, j j: Int) -> Int { get { 1 } set {} }; subscript(s: String) -> Int { get { 1 } _modify { fatalError() } } ; unowned(unsafe) var uu: L0?; var clos: () -> Void = {}; var tup: (Int, Int) = (1, 2); let c: Int = 1; var opt: Int? ; var iuo: Int! }
class L1: L0 { override var obs: Int { didSet {} }; override var lz: Int { get { 1 } set {} }; override class var cv: Int { get { 2 } set {} }; override var fs: Int { willSet {} }; override subscript<T>(t: T) -> Int { 2 }; override subscript(i: Int, j j: Int) -> Int { get { 1 } set {} }; override var opt: Int? { get { nil } set {} }; override var iuo: Int! { get { nil } set {} }; override subscript(s: String) -> Int { get { 1 } set {} } }
class L2: L1 { override var obs: Int { get { 1 } set {} }; override final var lz: Int { get { 1 } set {} }; override var ps: Int { get { 1 } set {} } }
class M0 { var ro: Int { 1 }; var rs: Int { get { 1 } set {} }; var ga: Int { get async throws { 1 } }; subscript(q q: Int) -> Int { get throws { 1 } } }
class M1: M0 { override var ro: Int { get { 1 } set {} }; override var ga: Int { get async { 1 } }; override subscript(q q: Int) -> Int { 1 } }
class M2: M1 { override var ro: Int { get { 1 } set {} }; override var ga: Int { 1 }; override subscript(q q: Int) -> Int { 1 } }
class M3: M0 { override var rs: Int { get { 1 } _modify { fatalError() } } }
class M4: M3 { override var rs: Int { didSet {} } }
open class V0 { open func o() {}; public func p() {}; fileprivate func f() {}; private func pr() {}; internal func i() {}; package func pk() {}; open var ov = 1; public internal(set) var pi = 1; required public init() {}; public final func fin() {}; open class func ocf() {} }
open class V1: V0 { open override func o() {}; open override func p() {}; internal override func f() {}; public override func i() {}; open override var pi: Int { get { 1 } set {} } }
public class V2: V1 { public override func f() {}; public override func i() {} }
class V3: V2 { override func f() {}; override func i() {}; override func pk() {} }
