import Foundation
func f(_ x: Any) -> Int {
    switch x {
    case let s as NSString: return s.length
    case is NSNumber: return 1
    case let d as [String: Int]: return d.count
    default: return 0
    }
}
func g(_ x: AnyObject) -> Bool { x is NSString }
func h(_ x: Any) -> String { do { throw x as! any Error } catch let e as NSError { return e.domain } catch { return "" } }
print(f("a"), f(3))
