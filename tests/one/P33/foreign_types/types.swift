import Foundation
import CoreGraphics
import CoreText
import Dispatch
import os
@inline(never) public func show(_ t: Any.Type) { print(t) }
@inline(never) public func box<T>(_ v: T) -> Any { v }
public func all() {
  show(CGRect.self); show(CGPoint.self); show(CGAffineTransform.self)     // C structs
  show(NSRange.self)                                                      // struct with a typedef of another name
  show(CGLineCap.self)                                                    // CF_ENUM
  show(ComparisonResult.self)                                             // NS_ENUM, renamed
  show(NSString.CompareOptions.self)                                      // NS_OPTIONS, nested name
  show(JSONSerialization.WritingOptions.self)
  show(CGImageAlphaInfo.self); show(CGBitmapInfo.self)
  show(Notification.Name.self); show(NSAttributedString.Key.self)         // typedef structs
  show(FileAttributeKey.self);
  show(CocoaError.Code.self); show(URLError.Code.self)
  show(CGImage.self); show(CGColor.self); show(CGContext.self); show(CGMutablePath.self); show(CGPath.self) // CF classes
  show(CFString.self); show(CFMutableString.self); show(CTFont.self); show(CFArray.self); show(CFRunLoop.self)
  show(timeval.self); show(timespec.self); show(fd_set.self); show(pthread_mutex_t.self); show(sockaddr_storage.self)
  show(in6_addr.self); show(in6_addr.__Unnamed_union___u6_addr.self)       // union in a struct
  show(DispatchQoS.QoSClass.self); show(qos_class_t.self); show(dispatch_time_t.self)
  show(UnsafePointer<CGRect>.self); show(FILE.self); show(Decimal.self); show(UUID.self); show(uuid_t.self)
  show(NSFastEnumerationState.self); show(OSLogType.self)
}
