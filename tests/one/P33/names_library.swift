// Names of types that come from C and of types in extensions of the library, read from an SDK image.
import Foundation
public class Q<T> { public init() {} }
public func ordered(_ a: Q<ComparisonResult>, _ b: [ComparisonResult], _ c: ComparisonResult?) {}
public func options(_ a: Q<NSString.CompareOptions>, _ b: Q<String.CompareOptions>) {}
public func policy(_ a: Q<URLRequest.CachePolicy>) {}
public func range(_ a: Q<NSRange>, _ b: Q<Notification.Name>) {}
public func length(_ a: Measurement<UnitLength>.FormatStyle, _ b: Q<Measurement<UnitLength>.AttributedStyle>) {}
public func bytes(_ a: Measurement<UnitInformationStorage>.FormatStyle.ByteCount) {}
