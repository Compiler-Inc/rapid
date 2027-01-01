import Foundation
func ob(_ x: Any) -> AnyObject { x as AnyObject }
func s(_ x: Any) -> String? { x as? String }
func n(_ x: AnyObject) -> Int? { x as? Int }
func ns(_ x: Any) -> NSString? { x as? NSString }
func arr(_ x: AnyObject) -> [Int]? { x as? [Int] }
func dic(_ x: AnyObject) -> [String: Int]? { x as? [String: Int] }
func err(_ x: any Error) -> NSError { x as NSError }
func str(_ x: NSString) -> String { x as String }
func dt(_ x: AnyObject) -> Date? { x as? Date }
