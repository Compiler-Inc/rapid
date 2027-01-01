import Foundation
struct Bad: Error {}
class Kind {}
protocol P {}
func f1(_ e: any Error) -> NSError { return e as NSError }
func f2(_ e: Bad) -> NSError { return e as NSError }
func f3(_ e: any Error) -> NSObject { return e as NSObject }
func f4(_ e: any P) -> AnyObject { return e as AnyObject }
func f5(_ e: Any) -> AnyObject { return e as AnyObject }
func f6(_ e: Int.Type) -> AnyObject { return e as AnyObject }
func f7(_ e: Kind.Type) -> AnyObject { return e as AnyObject }
func f8(_ e: [any Error]) -> [NSError] { return e as [NSError] }
func f9(_ e: any P) -> NSError { return e as NSError }
