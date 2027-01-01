public protocol Ci { associatedtype AllCases: Collection = [Self] where AllCases.Element == Self; static var allCases: AllCases { get } }
public protocol Cj { associatedtype AllCases: Collection = [Self] where Self == AllCases.Element }
public protocol Ck: CaseIterable {}
public protocol Cl: SetAlgebra {}
public protocol Cm: OptionSet {}
public protocol Cn: Sequence {}
public protocol Co: Collection {}
