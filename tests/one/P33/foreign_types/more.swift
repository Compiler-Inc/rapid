import Foundation
import WebKit
import AVFoundation
import CoreLocation
import Security
import UIKit
import Accelerate
@inline(never) public func show(_ t: Any.Type) { print(t) }
public func all() {
  // errors: a struct around an NSError, and the codes
  show(WKError.self); show(WKError.Code.self); show(AVError.self); show(CLError.self); show(CLError.Code.self); show(CGError.self)
  show(UIView.AnimationOptions.self); show(UIFont.Weight.self); show(SecAccessControlCreateFlags.self)
  show(CMTime.self); show(CMTimeFlags.self); show(AudioStreamBasicDescription.self); show(AudioBufferList.self); show(CMSampleBuffer.self)
  show(CLLocationCoordinate2D.self); show(CATransform3D.self); show(CGPathElement.self); show(CGPathElementType.self)
  show(UIEdgeInsets.self); show(NSDirectionalEdgeInsets.self)
  show(AVMediaType.self); show(CALayerContentsGravity.self); show(UIContentSizeCategory.self)
  show(CGFunctionCallbacks.self); show(CMBlockBufferCustomBlockSource.self); show(HostCallbackInfo.self)
  show(CVPixelBuffer.self); show(CVBuffer.self); show(SecKey.self); show(CFUUID.self); show(vImage_Buffer.self)
  // bit fields, and a union without a name
  show(ip.self); show(tcphdr.self); show(glob_t.self)
}
