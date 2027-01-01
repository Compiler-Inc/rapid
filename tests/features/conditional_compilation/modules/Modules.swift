#if canImport(Darwin.C)
import Darwin
#endif
#if canImport(SwiftUI, _version: 5) && canImport(CoreGraphics)
import CoreGraphics
let newer = true
#else
let newer = false
#endif
#if canImport(CoreData, _version: 99999)
let future = true
#else
let future = false
#endif
#if canImport(_StringProcessing)
let regexes = 1
#else
let regexes = 0
#endif
#if canImport(UIKit)
let kit = "ui"
#elseif canImport(AppKit)
let kit = "app"
#endif
func f() -> Double { floor(2.5) + Double(CGFloat(1)) }
func parts() -> [Bool] {
    var found: [Bool] = []
    #if canImport(Darwin.C.stdio) && canImport(os.log)
    found.append(true)
    #endif
    #if canImport(Darwin.NoSuchPart) || canImport(CoreGraphics.CGImage)
    found.append(false)
    #endif
    #if canImport(CoreData, _underlyingVersion: 100) && !canImport(CoreData, _underlyingVersion: 99999)
    found.append(true)
    #endif
    #if canImport(SQLite3, _version: 99999)
    found.append(true)
    #endif
    return found
}
