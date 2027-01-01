import QuartzCore
import Foundation
import CoreGraphics

func headers(_ r: NSMutableURLRequest) { r.allHTTPHeaderFields = ["A": "b"]; show(r.allHTTPHeaderFields!["A"]) }
