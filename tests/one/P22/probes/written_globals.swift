final class Thing { init() {} }
enum One { case only }
enum Side { case left, right }
enum Load { case none, number(Int), text(String) }
indirect enum Tree { case leaf, node(Int) }
struct Pair { var a: Int; var b: Int?; init(a: Int) { self.a = a } }
let tenth = 0.1
let small: Float = 0.1
let great = 1e10
let one = One.only
var side = Side.right
let sideMaybe: Side? = .left
let sideTwice: Side?? = nil
let load = Load.none
let loadNumber = Load.number(3)
let loadText = Load.text("a")
let leaf = Tree.leaf
let node = Tree.node(4)
var textNil: String? = nil
var thingNil: Thing? = nil
var anyNil: Any? = nil
var pairNil: Pair? = nil
let pair = (1, 2.5)
let nested = (1, (2, Side.left), 0.1)
let withNil: (Int?, Thing?) = (nil, nil)
let withText = (1, "a")
let unit: Void = ()
let numbers: (UInt8, Int32) = (1, -2)
let point = Pair(a: 1)
let work: (Thing) -> Thing = { let other = $0; return other }
enum Space {
    static let side = Side.left
    static var maybe: Thing? = nil
    static let pair = (1, 2)
}
