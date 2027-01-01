/* Types with `any`, where the dump puts parentheses. */
protocol Measured<Unit> { associatedtype Unit }
protocol Plain {}
protocol Bound: AnyObject {}
class Root {}

struct Anys {
    var sized: any Measured<Int>
    var maybeMeasured: (any Measured<Int>)?
    var twice: (any Measured<Int>)??
    var list: [(any Measured<Int>)?]
    var classAndPlain: (Root & Plain)?
    var classAndMeasured: (Root & Measured<Int>)?
    var object: (any Plain & AnyObject)?
    var sizedObject: (any Measured<Int> & AnyObject)?
    var bound: (any Bound)?
    var both: (any Plain & Bound)?
    var anything: Any?
    var anyObject: AnyObject?
    var work: (() -> Void)?
    var plainType: (any Plain).Type
    var bothType: (any Plain & Bound).Type
    var sizedType: (any Measured<Int>).Type
    var workType: (() -> Void).Type
    var anyType: Any.Type
    var maybeType: (any Measured<Int>.Type)?
    var someType: any (Plain & Bound).Type
}
