import Foundation
class V19: NSObject { var a = 1; @objc var b = "b"; @objc dynamic var c = 2.5; override var description: String { "V19!" } }
class W19: V19 { var d = [1]; override var debugDescription: String { "Wd" } }
struct R19 { var r = NSRange(location: 1, length: 2); var p = CGPoint(x: 1, y: 2); var s = CGSize(width: 1, height: 1); var c = ComparisonResult.orderedAscending; var u = NSString("q"); var k = NSNotification.Name("n") }
func runObjcMirror() { let w = W19(); print(w); debugPrint(w); print(Mirror(reflecting: w).children.map { $0.label! }, Mirror(reflecting: w).superclassMirror!.children.map { "\($0.label!)=\($0.value)" }); print(R19().p, R19().c, type(of: R19().c)); for c in Mirror(reflecting: R19()).children { print(c.label!, type(of: c.value), Mirror(reflecting: c.value).children.map { $0.label ?? "-" }) } }
