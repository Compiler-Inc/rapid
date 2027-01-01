import Foundation

func text(_ x: String) -> CFString { x as CFString }
func textBack(_ x: CFString) -> String { x as String }
func object(_ x: NSString) -> CFString { x as CFString }
func objectBack(_ x: CFString) -> NSString { x as NSString }
func maybe(_ x: String?) -> CFString? { x as CFString? }
func values(_ x: [Any]) -> CFArray { x as CFArray }
func table(_ x: [String: Any]) -> CFDictionary { x as CFDictionary }
func bytes(_ x: Data) -> CFData { x as CFData }
func bytesBack(_ x: CFData) -> Data { x as Data }
func place(_ x: URL) -> CFURL { x as CFURL }
func placeBack(_ x: CFURL) -> URL { x as URL }
func number(_ x: Int) -> CFNumber { x as CFNumber }
func truth(_ x: Bool) -> CFBoolean { x as CFBoolean }
func failure(_ x: any Error) -> CFError { x as CFError }
func forced(_ x: AnyObject) -> CFString { x as! CFString }
func listed(_ x: CFArray) -> [NSString] { x as! [NSString] }
