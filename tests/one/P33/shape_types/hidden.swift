public protocol PA<X> { associatedtype X }
protocol IA<X> { associatedtype X }
protocol IP {}
class IC {}
struct IS {}
class IG<T> {}
@usableFromInline protocol UP<X> { associatedtype X }
fileprivate protocol FP<X> { associatedtype X }
public class PO { protocol In<X> { associatedtype X } }

struct Cases {
    var h01: any IA<Int>
    var h02: any PA<Int> & IP
    var h03: any IC & PA<Int>
    var h04: any PA<IS>
    var h05: any UP<Int>
    var h06: any IG<Int> & PA<Int>
    var h07: (any IA<Int>).Type
    var h08: any IA<Int>.Type
    fileprivate var h09: any FP<Int>
    fileprivate var h10: any FP<S>.Type
    var h11: any PO.In<Int>
}
struct S {}
