import Foundation
import Combine
import CoreData
class M: NSManagedObject { @NSManaged var a: Int; @NSManaged var s: String?; @NSManaged func addToX(_ v: NSObject) }
class OO: NSObject, ObservableObject { @Published var a = 0; let b = "" }
class EN: NSObject { indirect enum E { case x(E), y }; var e: E = .y; var t: (NSObject, String)? = nil; var ex: any Error = NSError(); var h: AnyHashable = 0; var u: UnsafeRawBufferPointer? ; var f: Float16 = 0; var s4: SIMD4<Float> = .zero; var opq: Task<Void, Never>? }
class MF: NSObject { let a: Int; let b: NSObject; init?(q: Int) { if q == 1 { return nil }; a = 1; b = NSObject(); if q == 2 { return nil }; super.init(); if q == 3 { return nil } } }
class ES: NSObject { var e: Void = (); var n: Never? = nil }
