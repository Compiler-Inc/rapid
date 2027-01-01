import Foundation

public protocol PA<X> { associatedtype X }
public protocol PE<X> { associatedtype X }
public protocol PC {}
public protocol PR<X>: PA { associatedtype X }
public protocol D1<X> { associatedtype X }
public protocol D2 { associatedtype X }
public protocol D4<X>: D2, D1 { associatedtype X }
@objc public protocol OP {}
open class H<T: PC> {}
open class CP: PC {}
open class CQ: CP {}
public struct S2: PC {}

public struct Cases {
    var r01: any H<S2> & PA<Int>            // the shape repeats what the superclass demands
    var r02: any PA<Int> & PE<Int>          // two members of one name
    var r03: any PA<Int> & OP               // points to a protocol of Objective-C
    var r04: any D4<Int>                    // which of three names is meant
    var r05: any PA<Int> & PR               // is not any PR<Int>
    var r06: any CQ & PC & PA<Int>          // PC follows from the superclass
    var r08: any RangeReplaceableCollection<Character> & RandomAccessCollection     // as r05
}
