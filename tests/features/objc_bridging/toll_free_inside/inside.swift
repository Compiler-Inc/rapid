import Foundation

func unwrapped(_ x: CFString!) -> NSString { x }
func orElse(_ x: NSString?, _ y: CFString) -> CFString { x ?? y }
func pair(_ x: NSString) -> (CFString, Int) { (x, 1) }
