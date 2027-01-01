import Foundation

enum Plain64: Hashable, Comparable, CaseIterable {
    case c00, c01, c02, c03, c04, c05, c06, c07
    case c08, c09, c10, c11, c12, c13, c14, c15
    case c16, c17, c18, c19, c20, c21, c22, c23
    case c24, c25, c26, c27, c28, c29, c30, c31
    case c32, c33, c34, c35, c36, c37, c38, c39
    case c40, c41, c42, c43, c44, c45, c46, c47
    case c48, c49, c50, c51, c52, c53, c54, c55
    case c56, c57, c58, c59, c60, c61, c62, c63
}

enum Mixed64: Hashable, Comparable {
    case e00
    case pInt(Int)
    case e02, e03, e04, e05, e06, e07
    case pStr(String)
    case e09, e10, e11, e12, e13, e14, e15
    case pPair(Int, String)
    case e17, e18, e19, e20, e21, e22, e23
    case e24, e25, e26, e27, e28, e29, e30, e31
    case e32, e33, e34, e35, e36, e37, e38, e39
    case e40, e41, e42, e43, e44, e45, e46, e47
    case e48, e49, e50, e51, e52, e53, e54, e55
    case e56, e57, e58, e59, e60, e61, e62, e63
}

enum SinglePayloadInt64: Hashable, Comparable {
    case value(Int)
    case e01, e02, e03, e04, e05, e06, e07
    case e08, e09, e10, e11, e12, e13, e14, e15
    case e16, e17, e18, e19, e20, e21, e22, e23
    case e24, e25, e26, e27, e28, e29, e30, e31
    case e32, e33, e34, e35, e36, e37, e38, e39
    case e40, e41, e42, e43, e44, e45, e46, e47
    case e48, e49, e50, e51, e52, e53, e54, e55
    case e56, e57, e58, e59, e60, e61, e62, e63
}

enum SinglePayloadStr64: Hashable, Comparable {
    case e00, e01, e02, e03, e04, e05, e06, e07
    case text(String)
    case e09, e10, e11, e12, e13, e14, e15
    case e16, e17, e18, e19, e20, e21, e22, e23
    case e24, e25, e26, e27, e28, e29, e30, e31
    case e32, e33, e34, e35, e36, e37, e38, e39
    case e40, e41, e42, e43, e44, e45, e46, e47
    case e48, e49, e50, e51, e52, e53, e54, e55
    case e56, e57, e58, e59, e60, e61, e62, e63
}

enum SingleCase: Hashable, Comparable {
    case only
}

enum Empty: Hashable {}

enum RawSparse: Int, Hashable {
    case first = 100
    case second = -5
    case third = 42
}

enum RawStr: String, Hashable {
    case zebra, alpha, middle
}

indirect enum Tree: Hashable {
    case empty
    case leaf(Int)
    case node(Tree, Tree)
}

@objc enum ObjCSparse: Int, Hashable {
    case a = 10
    case b = 3
    case c = 42
}
