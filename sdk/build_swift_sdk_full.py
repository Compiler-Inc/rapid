#!/usr/bin/env python3
"""Build full mmap'd iOS Simulator Swift + ObjC SDK interface table (RSWK2).

Indexes real Apple SDK .swiftinterface files, ObjC/C .h headers, and .tbd exports
from the active iPhoneSimulator SDK (or --sdk-path). Zero hardcoded app/user types.

Emits RSWK2 little-endian binary format matching sdk_swift_v2.h:
  - Header (192 bytes)
  - Module table (40 bytes) + re-export uint32 table
  - Type table (56 bytes) with parent_type_idx & @_originallyDefinedIn orig_mod
  - Member table (44 bytes, contiguous by (type_idx, name)) with sig summary & flags
  - Free function table (44 bytes, contiguous by (mod_idx, name))
  - ObjC class table (40 bytes, with resolved super_idx)
  - ObjC property table (24 bytes, contiguous by (class_idx, name))
  - ObjC selector table (20 bytes, contiguous by (class_idx, name))
  - ObjC selector-by-name indirection table (uint32[])
  - ABI entry table (20 bytes, verified against SDK .tbd / symmap)
  - 64-bit FNV-1a open-addressing hash tables (O(1) lookup, load factor <= 0.5)
  - Interned NUL-terminated UTF-8 string arena (byte 0 = 0x00)
"""
from __future__ import annotations

import argparse
import mmap
import re
import struct
import subprocess
import tempfile
import time
from collections import defaultdict, deque
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Set, Tuple

HERE = Path(__file__).resolve().parent
DEFAULT_OUT = HERE / "ios_sim_swift_sdk_full.bin"
DEFAULT_SYMMAP = HERE.parent.parent / "rapid-ld" / "ios_sim_symmap.bin"

# Requested major iOS Simulator SDK frameworks/modules (only those present in SDK are indexed).
TARGET_MODULES: List[str] = [
    # Standard library & runtime
    "Swift",
    "SwiftOnoneSupport",
    "_Concurrency",
    "_StringProcessing",
    "RegexBuilder",
    "Darwin",
    "Dispatch",
    "ObjectiveC",
    "Synchronization",
    "System",
    # Core & Graphics
    "CoreFoundation",
    "CoreGraphics",
    "CoreText",
    "CoreImage",
    "QuartzCore",
    "CoreAnimation",
    "CoreMedia",
    "CoreVideo",
    "CoreTransferable",
    "UniformTypeIdentifiers",
    "Metal",
    # App / UI / Reactive / Data
    "Foundation",
    "Combine",
    "Observation",
    "SwiftUICore",
    "SwiftUI",
    "UIKit",
    "SwiftData",
    "CoreData",
    "Accessibility",
    "DeveloperToolsSupport",
    # System Frameworks
    "CoreLocation",
    "MapKit",
    "AVFoundation",
    "AVFAudio",
    "UserNotifications",
    "StoreKit",
    "WidgetKit",
    "ActivityKit",
    "CryptoKit",
    "Network",
    "WebKit",
    "AuthenticationServices",
    "CoreHaptics",
    "Photos",
    "PhotosUI",
    "OSLog",
    "os",
    "CoreMotion",
]

# Type kinds (match sdk_swift_v2.h)
TYPE_STRUCT = 1
TYPE_ENUM = 2
TYPE_CLASS = 3
TYPE_PROTOCOL = 4
TYPE_TYPEALIAS = 5
TYPE_ACTOR = 6

TYPE_KIND_MAP = {
    "struct": TYPE_STRUCT,
    "enum": TYPE_ENUM,
    "class": TYPE_CLASS,
    "protocol": TYPE_PROTOCOL,
    "typealias": TYPE_TYPEALIAS,
    "actor": TYPE_ACTOR,
}

# Type flags
TFLAG_FROZEN = 1 << 0
TFLAG_GENERIC = 1 << 1
TFLAG_MAIN_ACTOR = 1 << 2
TFLAG_PROPERTY_WRAPPER = 1 << 3
TFLAG_OBJC = 1 << 4
TFLAG_SENDABLE = 1 << 5
TFLAG_NONCOPYABLE = 1 << 6
TFLAG_HAS_ORIG_MOD = 1 << 7
TFLAG_FINAL = 1 << 8
TFLAG_OPEN = 1 << 9
TFLAG_FROM_C_HEADER = 1 << 10
TFLAG_TBD_VERIFIED = 1 << 11

# Member kinds
MEM_INIT = 1
MEM_FUNC = 2
MEM_VAR = 3
MEM_LET = 4
MEM_SUBSCRIPT = 5
MEM_CASE = 6
MEM_TYPEALIAS = 7
MEM_OPERATOR = 8

# Member flags
MFLAG_STATIC = 1 << 0
MFLAG_MUTATING = 1 << 1
MFLAG_THROWING = 1 << 2
MFLAG_ASYNC = 1 << 3
MFLAG_INLINABLE = 1 << 4
MFLAG_MAIN_ACTOR = 1 << 5
MFLAG_DISFAVORED = 1 << 6
MFLAG_NONMUTATING_SET = 1 << 7
MFLAG_HAS_SETTER = 1 << 8
MFLAG_OPTIONAL_INIT = 1 << 9
MFLAG_CLASS_MEMBER = 1 << 10
MFLAG_RETHROWS = 1 << 11

# ObjC flags
OFLAG_PROTOCOL = 1 << 0
OFLAG_TBD_VERIFIED = 1 << 1

# ObjC property flags
PFLAG_READONLY = 1 << 0
PFLAG_CLASS = 1 << 1
PFLAG_COPY = 1 << 2
PFLAG_STRONG = 1 << 3
PFLAG_WEAK = 1 << 4
PFLAG_ASSIGN = 1 << 5
PFLAG_NONATOMIC = 1 << 6
PFLAG_NULLABLE = 1 << 7

# ObjC selector flags
SFLAG_CLASS = 1 << 0
SFLAG_OPTIONAL = 1 << 1
SFLAG_GETTER = 1 << 2
SFLAG_SETTER = 1 << 3
SFLAG_CATEGORY = 1 << 4

# ABI kinds
ABI_NOMINAL = 1
ABI_DESCRIPTOR = 2
ABI_ACCESSOR = 3
ABI_INIT = 4
ABI_FUNC = 5
ABI_GETTER = 6
ABI_SETTER = 7
ABI_PROTO_DESC = 8
ABI_PROTO_WITNESS = 9
ABI_CONFORMANCE = 10
ABI_METHOD_DESC = 11
ABI_DISPATCH_THUNK = 12
ABI_OPAQUE_DESC = 13
ABI_PROTO_BASE = 14
ABI_ASSOC_TYPE = 15
ABI_OBJC_CLASS = 16

EMPTY_SLOT = 0xFFFFFFFF

# Layout section constants (match sdk_swift_v2.h)
LAYOUT_MAGIC = b"RLYT"
LAYOUT_VERSION = 1
LFLAG_POD = 1 << 0
LFLAG_RESILIENT = 1 << 1
LFLAG_REFERENCE = 1 << 2
LFLAG_EXTRA_INHAB = 1 << 3

# Ubiquitous Apple SDK types to probe empirically via swiftc MemoryLayout<T>.
# Tuple: (module, display_name, swift_type_expr, import_mod)
LAYOUT_PROBE_TYPES: List[Tuple[str, str, str, str]] = [
    # Swift (48)
    ("Swift", "Int", "Swift.Int", "Swift"),
    ("Swift", "Int8", "Swift.Int8", "Swift"),
    ("Swift", "Int16", "Swift.Int16", "Swift"),
    ("Swift", "Int32", "Swift.Int32", "Swift"),
    ("Swift", "Int64", "Swift.Int64", "Swift"),
    ("Swift", "UInt", "Swift.UInt", "Swift"),
    ("Swift", "UInt8", "Swift.UInt8", "Swift"),
    ("Swift", "UInt16", "Swift.UInt16", "Swift"),
    ("Swift", "UInt32", "Swift.UInt32", "Swift"),
    ("Swift", "UInt64", "Swift.UInt64", "Swift"),
    ("Swift", "Bool", "Swift.Bool", "Swift"),
    ("Swift", "Float", "Swift.Float", "Swift"),
    ("Swift", "Float16", "Swift.Float16", "Swift"),
    ("Swift", "Double", "Swift.Double", "Swift"),
    ("Swift", "String", "Swift.String", "Swift"),
    ("Swift", "StaticString", "Swift.StaticString", "Swift"),
    ("Swift", "Substring", "Swift.Substring", "Swift"),
    ("Swift", "Character", "Swift.Character", "Swift"),
    ("Swift", "Unicode.Scalar", "Swift.Unicode.Scalar", "Swift"),
    ("Swift", "String.Index", "Swift.String.Index", "Swift"),
    ("Swift", "String.UTF8View.Index", "Swift.String.UTF8View.Index", "Swift"),
    ("Swift", "UTF8.CodeUnit", "Swift.UTF8.CodeUnit", "Swift"),
    ("Swift", "UTF16.CodeUnit", "Swift.UTF16.CodeUnit", "Swift"),
    ("Swift", "UTF32.CodeUnit", "Swift.UTF32.CodeUnit", "Swift"),
    ("Swift", "Range<Int>", "Swift.Range<Swift.Int>", "Swift"),
    ("Swift", "ClosedRange<Int>", "Swift.ClosedRange<Swift.Int>", "Swift"),
    ("Swift", "PartialRangeFrom<Int>", "Swift.PartialRangeFrom<Swift.Int>", "Swift"),
    ("Swift", "PartialRangeUpTo<Int>", "Swift.PartialRangeUpTo<Swift.Int>", "Swift"),
    ("Swift", "PartialRangeThrough<Int>", "Swift.PartialRangeThrough<Swift.Int>", "Swift"),
    ("Swift", "Duration", "Swift.Duration", "Swift"),
    ("Swift", "ContinuousClock.Instant", "Swift.ContinuousClock.Instant", "Swift"),
    ("Swift", "SuspendingClock.Instant", "Swift.SuspendingClock.Instant", "Swift"),
    ("Swift", "ObjectIdentifier", "Swift.ObjectIdentifier", "Swift"),
    ("Swift", "AnyKeyPath", "Swift.AnyKeyPath", "Swift"),
    ("Swift", "AnyHashable", "Swift.AnyHashable", "Swift"),
    ("Swift", "UnsafeRawPointer", "Swift.UnsafeRawPointer", "Swift"),
    ("Swift", "UnsafeMutableRawPointer", "Swift.UnsafeMutableRawPointer", "Swift"),
    ("Swift", "UnsafePointer<Int>", "Swift.UnsafePointer<Swift.Int>", "Swift"),
    ("Swift", "UnsafeBufferPointer<UInt8>", "Swift.UnsafeBufferPointer<Swift.UInt8>", "Swift"),
    ("Swift", "Result<Int, Error>", "Swift.Result<Swift.Int, any Swift.Error>", "Swift"),
    ("Swift", "Optional<Int>", "Swift.Optional<Swift.Int>", "Swift"),
    ("Swift", "Optional<Bool>", "Swift.Optional<Swift.Bool>", "Swift"),
    ("Swift", "Optional<Double>", "Swift.Optional<Swift.Double>", "Swift"),
    ("Swift", "Optional<String>", "Swift.Optional<Swift.String>", "Swift"),
    ("Swift", "Array<Int>", "Swift.Array<Swift.Int>", "Swift"),
    ("Swift", "Array<String>", "Swift.Array<Swift.String>", "Swift"),
    ("Swift", "Dictionary<String, Int>", "Swift.Dictionary<Swift.String, Swift.Int>", "Swift"),
    ("Swift", "Dictionary<String, String>", "Swift.Dictionary<Swift.String, Swift.String>", "Swift"),
    ("Swift", "Set<String>", "Swift.Set<Swift.String>", "Swift"),
    ("Swift", "Set<Int>", "Swift.Set<Swift.Int>", "Swift"),
    ("Swift", "Slice<Array<Int>>", "Swift.Slice<Swift.Array<Swift.Int>>", "Swift"),
    ("Swift", "StrideTo<Int>", "Swift.StrideTo<Swift.Int>", "Swift"),
    ("Swift", "StrideThrough<Int>", "Swift.StrideThrough<Swift.Int>", "Swift"),
    ("Swift", "SIMD2<Float>", "Swift.SIMD2<Swift.Float>", "Swift"),
    ("Swift", "SIMD3<Float>", "Swift.SIMD3<Swift.Float>", "Swift"),
    ("Swift", "SIMD4<Float>", "Swift.SIMD4<Swift.Float>", "Swift"),
    ("Swift", "SIMD2<Double>", "Swift.SIMD2<Swift.Double>", "Swift"),
    ("Swift", "SIMD4<Double>", "Swift.SIMD4<Swift.Double>", "Swift"),
    # Foundation (56)
    ("Foundation", "Date", "Foundation.Date", "Foundation"),
    ("Foundation", "UUID", "Foundation.UUID", "Foundation"),
    ("Foundation", "URL", "Foundation.URL", "Foundation"),
    ("Foundation", "Data", "Foundation.Data", "Foundation"),
    ("Foundation", "Decimal", "Foundation.Decimal", "Foundation"),
    ("Foundation", "Locale", "Foundation.Locale", "Foundation"),
    ("Foundation", "Locale.Language", "Foundation.Locale.Language", "Foundation"),
    ("Foundation", "Locale.Components", "Foundation.Locale.Components", "Foundation"),
    ("Foundation", "Calendar", "Foundation.Calendar", "Foundation"),
    ("Foundation", "Calendar.Component", "Foundation.Calendar.Component", "Foundation"),
    ("Foundation", "Calendar.Identifier", "Foundation.Calendar.Identifier", "Foundation"),
    ("Foundation", "TimeZone", "Foundation.TimeZone", "Foundation"),
    ("Foundation", "IndexPath", "Foundation.IndexPath", "Foundation"),
    ("Foundation", "IndexSet", "Foundation.IndexSet", "Foundation"),
    ("Foundation", "DateComponents", "Foundation.DateComponents", "Foundation"),
    ("Foundation", "DateInterval", "Foundation.DateInterval", "Foundation"),
    ("Foundation", "URLRequest", "Foundation.URLRequest", "Foundation"),
    ("Foundation", "URLRequest.CachePolicy", "Foundation.URLRequest.CachePolicy", "Foundation"),
    ("Foundation", "URLResponse", "Foundation.URLResponse", "Foundation"),
    ("Foundation", "HTTPURLResponse", "Foundation.HTTPURLResponse", "Foundation"),
    ("Foundation", "URLComponents", "Foundation.URLComponents", "Foundation"),
    ("Foundation", "URLQueryItem", "Foundation.URLQueryItem", "Foundation"),
    ("Foundation", "URLResourceValues", "Foundation.URLResourceValues", "Foundation"),
    ("Foundation", "PersonNameComponents", "Foundation.PersonNameComponents", "Foundation"),
    ("Foundation", "AttributeContainer", "Foundation.AttributeContainer", "Foundation"),
    ("Foundation", "AttributedString", "Foundation.AttributedString", "Foundation"),
    ("Foundation", "AttributedSubstring", "Foundation.AttributedSubstring", "Foundation"),
    ("Foundation", "CharacterSet", "Foundation.CharacterSet", "Foundation"),
    ("Foundation", "Notification", "Foundation.Notification", "Foundation"),
    ("Foundation", "Notification.Name", "Foundation.Notification.Name", "Foundation"),
    ("Foundation", "OperatingSystemVersion", "Foundation.OperatingSystemVersion", "Foundation"),
    ("Foundation", "TimeInterval", "Foundation.TimeInterval", "Foundation"),
    ("Foundation", "NSRange", "Foundation.NSRange", "Foundation"),
    ("Foundation", "CGFloat", "CoreFoundation.CGFloat", "CoreGraphics"),
    ("Foundation", "Measurement<UnitLength>", "Foundation.Measurement<Foundation.UnitLength>", "Foundation"),
    ("Foundation", "Measurement<UnitDuration>", "Foundation.Measurement<Foundation.UnitDuration>", "Foundation"),
    ("Foundation", "Measurement<UnitTemperature>", "Foundation.Measurement<Foundation.UnitTemperature>", "Foundation"),
    ("Foundation", "Measurement<UnitAngle>", "Foundation.Measurement<Foundation.UnitAngle>", "Foundation"),
    ("Foundation", "NSObject", "Foundation.NSObject", "Foundation"),
    ("Foundation", "NSString", "Foundation.NSString", "Foundation"),
    ("Foundation", "NSNumber", "Foundation.NSNumber", "Foundation"),
    ("Foundation", "NSData", "Foundation.NSData", "Foundation"),
    ("Foundation", "NSDate", "Foundation.NSDate", "Foundation"),
    ("Foundation", "NSURL", "Foundation.NSURL", "Foundation"),
    ("Foundation", "NSUUID", "Foundation.NSUUID", "Foundation"),
    ("Foundation", "NSError", "Foundation.NSError", "Foundation"),
    ("Foundation", "NSArray", "Foundation.NSArray", "Foundation"),
    ("Foundation", "NSDictionary", "Foundation.NSDictionary", "Foundation"),
    ("Foundation", "NSSet", "Foundation.NSSet", "Foundation"),
    ("Foundation", "JSONEncoder", "Foundation.JSONEncoder", "Foundation"),
    ("Foundation", "JSONDecoder", "Foundation.JSONDecoder", "Foundation"),
    ("Foundation", "DateFormatter", "Foundation.DateFormatter", "Foundation"),
    ("Foundation", "NumberFormatter", "Foundation.NumberFormatter", "Foundation"),
    ("Foundation", "ISO8601DateFormatter", "Foundation.ISO8601DateFormatter", "Foundation"),
    ("Foundation", "URLSession", "Foundation.URLSession", "Foundation"),
    ("Foundation", "URLSessionConfiguration", "Foundation.URLSessionConfiguration", "Foundation"),
    ("Foundation", "UserDefaults", "Foundation.UserDefaults", "Foundation"),
    ("Foundation", "FileManager", "Foundation.FileManager", "Foundation"),
    ("Foundation", "Bundle", "Foundation.Bundle", "Foundation"),
    ("Foundation", "ProcessInfo", "Foundation.ProcessInfo", "Foundation"),
    ("Foundation", "RunLoop", "Foundation.RunLoop", "Foundation"),
    ("Foundation", "Timer", "Foundation.Timer", "Foundation"),
    ("Foundation", "OperationQueue", "Foundation.OperationQueue", "Foundation"),
    ("Foundation", "ComparisonResult", "Foundation.ComparisonResult", "Foundation"),
    ("Foundation", "String.Encoding", "Swift.String.Encoding", "Foundation"),
    # CoreGraphics / QuartzCore (24)
    ("CoreGraphics", "CGFloat", "CoreGraphics.CGFloat", "CoreGraphics"),
    ("CoreGraphics", "CGPoint", "CoreGraphics.CGPoint", "CoreGraphics"),
    ("CoreGraphics", "CGSize", "CoreGraphics.CGSize", "CoreGraphics"),
    ("CoreGraphics", "CGRect", "CoreGraphics.CGRect", "CoreGraphics"),
    ("CoreGraphics", "CGVector", "CoreGraphics.CGVector", "CoreGraphics"),
    ("CoreGraphics", "CGAffineTransform", "CoreGraphics.CGAffineTransform", "CoreGraphics"),
    ("CoreGraphics", "CGLineCap", "CoreGraphics.CGLineCap", "CoreGraphics"),
    ("CoreGraphics", "CGLineJoin", "CoreGraphics.CGLineJoin", "CoreGraphics"),
    ("CoreGraphics", "CGPathDrawingMode", "CoreGraphics.CGPathDrawingMode", "CoreGraphics"),
    ("CoreGraphics", "CGBlendMode", "CoreGraphics.CGBlendMode", "CoreGraphics"),
    ("CoreGraphics", "CGColorRenderingIntent", "CoreGraphics.CGColorRenderingIntent", "CoreGraphics"),
    ("CoreGraphics", "CGColor", "CoreGraphics.CGColor", "CoreGraphics"),
    ("CoreGraphics", "CGImage", "CoreGraphics.CGImage", "CoreGraphics"),
    ("CoreGraphics", "CGPath", "CoreGraphics.CGPath", "CoreGraphics"),
    ("CoreGraphics", "CGMutablePath", "CoreGraphics.CGMutablePath", "CoreGraphics"),
    ("CoreGraphics", "CGContext", "CoreGraphics.CGContext", "CoreGraphics"),
    ("CoreGraphics", "CGColorSpace", "CoreGraphics.CGColorSpace", "CoreGraphics"),
    ("CoreGraphics", "CGGradient", "CoreGraphics.CGGradient", "CoreGraphics"),
    ("QuartzCore", "CATransform3D", "QuartzCore.CATransform3D", "QuartzCore"),
    ("QuartzCore", "CACornerMask", "QuartzCore.CACornerMask", "QuartzCore"),
    ("QuartzCore", "CALayer", "QuartzCore.CALayer", "QuartzCore"),
    ("QuartzCore", "CAAnimation", "QuartzCore.CAAnimation", "QuartzCore"),
    ("QuartzCore", "CABasicAnimation", "QuartzCore.CABasicAnimation", "QuartzCore"),
    ("QuartzCore", "CASpringAnimation", "QuartzCore.CASpringAnimation", "QuartzCore"),
    ("QuartzCore", "CAShapeLayer", "QuartzCore.CAShapeLayer", "QuartzCore"),
    ("QuartzCore", "CAGradientLayer", "QuartzCore.CAGradientLayer", "QuartzCore"),
    ("QuartzCore", "CATextLayer", "QuartzCore.CATextLayer", "QuartzCore"),
    ("QuartzCore", "CADisplayLink", "QuartzCore.CADisplayLink", "QuartzCore"),
    ("QuartzCore", "CAMediaTimingFunction", "QuartzCore.CAMediaTimingFunction", "QuartzCore"),
    # CoreLocation / MapKit (20)
    ("CoreLocation", "CLLocationCoordinate2D", "CoreLocation.CLLocationCoordinate2D", "CoreLocation"),
    ("CoreLocation", "CLLocationDegrees", "CoreLocation.CLLocationDegrees", "CoreLocation"),
    ("CoreLocation", "CLLocationDistance", "CoreLocation.CLLocationDistance", "CoreLocation"),
    ("CoreLocation", "CLLocationDirection", "CoreLocation.CLLocationDirection", "CoreLocation"),
    ("CoreLocation", "CLLocationAccuracy", "CoreLocation.CLLocationAccuracy", "CoreLocation"),
    ("CoreLocation", "CLAuthorizationStatus", "CoreLocation.CLAuthorizationStatus", "CoreLocation"),
    ("CoreLocation", "CLAccuracyAuthorization", "CoreLocation.CLAccuracyAuthorization", "CoreLocation"),
    ("CoreLocation", "CLLocation", "CoreLocation.CLLocation", "CoreLocation"),
    ("CoreLocation", "CLHeading", "CoreLocation.CLHeading", "CoreLocation"),
    ("CoreLocation", "CLPlacemark", "CoreLocation.CLPlacemark", "CoreLocation"),
    ("CoreLocation", "CLRegion", "CoreLocation.CLRegion", "CoreLocation"),
    ("CoreLocation", "CLCircularRegion", "CoreLocation.CLCircularRegion", "CoreLocation"),
    ("CoreLocation", "CLLocationManager", "CoreLocation.CLLocationManager", "CoreLocation"),
    ("MapKit", "MKCoordinateSpan", "MapKit.MKCoordinateSpan", "MapKit"),
    ("MapKit", "MKCoordinateRegion", "MapKit.MKCoordinateRegion", "MapKit"),
    ("MapKit", "MKMapPoint", "MapKit.MKMapPoint", "MapKit"),
    ("MapKit", "MKMapSize", "MapKit.MKMapSize", "MapKit"),
    ("MapKit", "MKMapRect", "MapKit.MKMapRect", "MapKit"),
    ("MapKit", "MKMapType", "MapKit.MKMapType", "MapKit"),
    ("MapKit", "MKUserTrackingMode", "MapKit.MKUserTrackingMode", "MapKit"),
    ("MapKit", "MKPointAnnotation", "MapKit.MKPointAnnotation", "MapKit"),
    ("MapKit", "MKMapView", "MapKit.MKMapView", "MapKit"),
    # SwiftUI (60)
    ("SwiftUI", "Color", "SwiftUI.Color", "SwiftUI"),
    ("SwiftUI", "Font", "SwiftUI.Font", "SwiftUI"),
    ("SwiftUI", "Font.Weight", "SwiftUI.Font.Weight", "SwiftUI"),
    ("SwiftUI", "Font.Design", "SwiftUI.Font.Design", "SwiftUI"),
    ("SwiftUI", "Font.TextStyle", "SwiftUI.Font.TextStyle", "SwiftUI"),
    ("SwiftUI", "Alignment", "SwiftUI.Alignment", "SwiftUI"),
    ("SwiftUI", "HorizontalAlignment", "SwiftUI.HorizontalAlignment", "SwiftUI"),
    ("SwiftUI", "VerticalAlignment", "SwiftUI.VerticalAlignment", "SwiftUI"),
    ("SwiftUI", "EdgeInsets", "SwiftUI.EdgeInsets", "SwiftUI"),
    ("SwiftUI", "Angle", "SwiftUI.Angle", "SwiftUI"),
    ("SwiftUI", "UnitPoint", "SwiftUI.UnitPoint", "SwiftUI"),
    ("SwiftUI", "Edge", "SwiftUI.Edge", "SwiftUI"),
    ("SwiftUI", "Edge.Set", "SwiftUI.Edge.Set", "SwiftUI"),
    ("SwiftUI", "Axis", "SwiftUI.Axis", "SwiftUI"),
    ("SwiftUI", "Axis.Set", "SwiftUI.Axis.Set", "SwiftUI"),
    ("SwiftUI", "Visibility", "SwiftUI.Visibility", "SwiftUI"),
    ("SwiftUI", "ContentMode", "SwiftUI.ContentMode", "SwiftUI"),
    ("SwiftUI", "ControlSize", "SwiftUI.ControlSize", "SwiftUI"),
    ("SwiftUI", "RoundedCornerStyle", "SwiftUI.RoundedCornerStyle", "SwiftUI"),
    ("SwiftUI", "ColorScheme", "SwiftUI.ColorScheme", "SwiftUI"),
    ("SwiftUI", "ColorSchemeContrast", "SwiftUI.ColorSchemeContrast", "SwiftUI"),
    ("SwiftUI", "LayoutDirection", "SwiftUI.LayoutDirection", "SwiftUI"),
    ("SwiftUI", "UserInterfaceSizeClass", "SwiftUI.UserInterfaceSizeClass", "SwiftUI"),
    ("SwiftUI", "TextAlignment", "SwiftUI.TextAlignment", "SwiftUI"),
    ("SwiftUI", "Text.TruncationMode", "SwiftUI.Text.TruncationMode", "SwiftUI"),
    ("SwiftUI", "HorizontalEdge", "SwiftUI.HorizontalEdge", "SwiftUI"),
    ("SwiftUI", "VerticalEdge", "SwiftUI.VerticalEdge", "SwiftUI"),
    ("SwiftUI", "NavigationPath", "SwiftUI.NavigationPath", "SwiftUI"),
    ("SwiftUI", "Transaction", "SwiftUI.Transaction", "SwiftUI"),
    ("SwiftUI", "Animation", "SwiftUI.Animation", "SwiftUI"),
    ("SwiftUI", "Spring", "SwiftUI.Spring", "SwiftUI"),
    ("SwiftUI", "UnitCurve", "SwiftUI.UnitCurve", "SwiftUI"),
    ("SwiftUI", "Binding<Bool>", "SwiftUI.Binding<Swift.Bool>", "SwiftUI"),
    ("SwiftUI", "Binding<Int>", "SwiftUI.Binding<Swift.Int>", "SwiftUI"),
    ("SwiftUI", "Binding<String>", "SwiftUI.Binding<Swift.String>", "SwiftUI"),
    ("SwiftUI", "Binding<Double>", "SwiftUI.Binding<Swift.Double>", "SwiftUI"),
    ("SwiftUI", "State<Bool>", "SwiftUI.State<Swift.Bool>", "SwiftUI"),
    ("SwiftUI", "State<Int>", "SwiftUI.State<Swift.Int>", "SwiftUI"),
    ("SwiftUI", "State<String>", "SwiftUI.State<Swift.String>", "SwiftUI"),
    ("SwiftUI", "State<Double>", "SwiftUI.State<Swift.Double>", "SwiftUI"),
    ("SwiftUI", "AnyView", "SwiftUI.AnyView", "SwiftUI"),
    ("SwiftUI", "Text", "SwiftUI.Text", "SwiftUI"),
    ("SwiftUI", "Image", "SwiftUI.Image", "SwiftUI"),
    ("SwiftUI", "ShadowStyle", "SwiftUI.ShadowStyle", "SwiftUI"),
    ("SwiftUI", "FillStyle", "SwiftUI.FillStyle", "SwiftUI"),
    ("SwiftUI", "StrokeStyle", "SwiftUI.StrokeStyle", "SwiftUI"),
    ("SwiftUI", "BlendMode", "SwiftUI.BlendMode", "SwiftUI"),
    ("SwiftUI", "SymbolRenderingMode", "SwiftUI.SymbolRenderingMode", "SwiftUI"),
    ("SwiftUI", "SafeAreaRegions", "SwiftUI.SafeAreaRegions", "SwiftUI"),
    ("SwiftUI", "SubmitLabel", "SwiftUI.SubmitLabel", "SwiftUI"),
    ("SwiftUI", "KeyboardShortcut", "SwiftUI.KeyboardShortcut", "SwiftUI"),
    ("SwiftUI", "EventModifiers", "SwiftUI.EventModifiers", "SwiftUI"),
    ("SwiftUI", "DynamicTypeSize", "SwiftUI.DynamicTypeSize", "SwiftUI"),
    ("SwiftUI", "LegibilityWeight", "SwiftUI.LegibilityWeight", "SwiftUI"),
    ("SwiftUI", "Prominence", "SwiftUI.Prominence", "SwiftUI"),
    ("SwiftUI", "Material", "SwiftUI.Material", "SwiftUI"),
    ("SwiftUI", "GeometryProxy", "SwiftUI.GeometryProxy", "SwiftUI"),
    ("SwiftUI", "ScrollViewProxy", "SwiftUI.ScrollViewProxy", "SwiftUI"),
    ("SwiftUI", "ProposedViewSize", "SwiftUI.ProposedViewSize", "SwiftUI"),
    ("SwiftUI", "GridItem", "SwiftUI.GridItem", "SwiftUI"),
    ("SwiftUI", "CoordinateSpace", "SwiftUI.CoordinateSpace", "SwiftUI"),
    ("SwiftUI", "Gradient", "SwiftUI.Gradient", "SwiftUI"),
    ("SwiftUI", "Gradient.Stop", "SwiftUI.Gradient.Stop", "SwiftUI"),
    ("SwiftUI", "AngularGradient", "SwiftUI.AngularGradient", "SwiftUI"),
    ("SwiftUI", "LinearGradient", "SwiftUI.LinearGradient", "SwiftUI"),
    ("SwiftUI", "RadialGradient", "SwiftUI.RadialGradient", "SwiftUI"),
    ("SwiftUI", "Color.Resolved", "SwiftUI.Color.Resolved", "SwiftUI"),
    ("SwiftUI", "RedactionReasons", "SwiftUI.RedactionReasons", "SwiftUI"),
    ("SwiftUI", "ScenePhase", "SwiftUI.ScenePhase", "SwiftUI"),
    ("SwiftUI", "VerticalEdge.Set", "SwiftUI.VerticalEdge.Set", "SwiftUI"),
    ("SwiftUI", "HorizontalEdge.Set", "SwiftUI.HorizontalEdge.Set", "SwiftUI"),
    ("SwiftUI", "DismissAction", "SwiftUI.DismissAction", "SwiftUI"),
    ("SwiftUI", "OpenURLAction", "SwiftUI.OpenURLAction", "SwiftUI"),
    # UIKit (56)
    ("UIKit", "UIEdgeInsets", "UIKit.UIEdgeInsets", "UIKit"),
    ("UIKit", "NSDirectionalEdgeInsets", "UIKit.NSDirectionalEdgeInsets", "UIKit"),
    ("UIKit", "UIOffset", "UIKit.UIOffset", "UIKit"),
    ("UIKit", "UIRectEdge", "UIKit.UIRectEdge", "UIKit"),
    ("UIKit", "UIRectCorner", "UIKit.UIRectCorner", "UIKit"),
    ("UIKit", "UIUserInterfaceStyle", "UIKit.UIUserInterfaceStyle", "UIKit"),
    ("UIKit", "UIUserInterfaceIdiom", "UIKit.UIUserInterfaceIdiom", "UIKit"),
    ("UIKit", "UIKeyboardType", "UIKit.UIKeyboardType", "UIKit"),
    ("UIKit", "UITextContentType", "UIKit.UITextContentType", "UIKit"),
    ("UIKit", "UIReturnKeyType", "UIKit.UIReturnKeyType", "UIKit"),
    ("UIKit", "UITextAutocapitalizationType", "UIKit.UITextAutocapitalizationType", "UIKit"),
    ("UIKit", "UITextAutocorrectionType", "UIKit.UITextAutocorrectionType", "UIKit"),
    ("UIKit", "UIControl.State", "UIKit.UIControl.State", "UIKit"),
    ("UIKit", "UIControl.Event", "UIKit.UIControl.Event", "UIKit"),
    ("UIKit", "UIView.ContentMode", "UIKit.UIView.ContentMode", "UIKit"),
    ("UIKit", "UIView.AnimationOptions", "UIKit.UIView.AnimationOptions", "UIKit"),
    ("UIKit", "UIModalPresentationStyle", "UIKit.UIModalPresentationStyle", "UIKit"),
    ("UIKit", "UIModalTransitionStyle", "UIKit.UIModalTransitionStyle", "UIKit"),
    ("UIKit", "UINavigationItem.LargeTitleDisplayMode", "UIKit.UINavigationItem.LargeTitleDisplayMode", "UIKit"),
    ("UIKit", "UIColor", "UIKit.UIColor", "UIKit"),
    ("UIKit", "UIFont", "UIKit.UIFont", "UIKit"),
    ("UIKit", "UIFont.Weight", "UIKit.UIFont.Weight", "UIKit"),
    ("UIKit", "UIFont.TextStyle", "UIKit.UIFont.TextStyle", "UIKit"),
    ("UIKit", "UIFontDescriptor", "UIKit.UIFontDescriptor", "UIKit"),
    ("UIKit", "UIImage", "UIKit.UIImage", "UIKit"),
    ("UIKit", "UIView", "UIKit.UIView", "UIKit"),
    ("UIKit", "UIViewController", "UIKit.UIViewController", "UIKit"),
    ("UIKit", "UINavigationController", "UIKit.UINavigationController", "UIKit"),
    ("UIKit", "UITabBarController", "UIKit.UITabBarController", "UIKit"),
    ("UIKit", "UIResponder", "UIKit.UIResponder", "UIKit"),
    ("UIKit", "UIScreen", "UIKit.UIScreen", "UIKit"),
    ("UIKit", "UIApplication", "UIKit.UIApplication", "UIKit"),
    ("UIKit", "UIWindow", "UIKit.UIWindow", "UIKit"),
    ("UIKit", "UIScene", "UIKit.UIScene", "UIKit"),
    ("UIKit", "UIScene.ActivationState", "UIKit.UIScene.ActivationState", "UIKit"),
    ("UIKit", "UIWindowScene", "UIKit.UIWindowScene", "UIKit"),
    ("UIKit", "UIFeedbackGenerator", "UIKit.UIFeedbackGenerator", "UIKit"),
    ("UIKit", "UIImpactFeedbackGenerator", "UIKit.UIImpactFeedbackGenerator", "UIKit"),
    ("UIKit", "UIImpactFeedbackGenerator.FeedbackStyle", "UIKit.UIImpactFeedbackGenerator.FeedbackStyle", "UIKit"),
    ("UIKit", "UINotificationFeedbackGenerator", "UIKit.UINotificationFeedbackGenerator", "UIKit"),
    ("UIKit", "UINotificationFeedbackGenerator.FeedbackType", "UIKit.UINotificationFeedbackGenerator.FeedbackType", "UIKit"),
    ("UIKit", "UIScrollView", "UIKit.UIScrollView", "UIKit"),
    ("UIKit", "UIScrollView.IndicatorStyle", "UIKit.UIScrollView.IndicatorStyle", "UIKit"),
    ("UIKit", "UITableView", "UIKit.UITableView", "UIKit"),
    ("UIKit", "UITableView.Style", "UIKit.UITableView.Style", "UIKit"),
    ("UIKit", "UITableViewCell", "UIKit.UITableViewCell", "UIKit"),
    ("UIKit", "UICollectionView", "UIKit.UICollectionView", "UIKit"),
    ("UIKit", "UICollectionViewCell", "UIKit.UICollectionViewCell", "UIKit"),
    ("UIKit", "UICollectionViewLayout", "UIKit.UICollectionViewLayout", "UIKit"),
    ("UIKit", "UICollectionViewFlowLayout", "UIKit.UICollectionViewFlowLayout", "UIKit"),
    ("UIKit", "UILabel", "UIKit.UILabel", "UIKit"),
    ("UIKit", "UIButton", "UIKit.UIButton", "UIKit"),
    ("UIKit", "UITextField", "UIKit.UITextField", "UIKit"),
    ("UIKit", "UITextView", "UIKit.UITextView", "UIKit"),
    ("UIKit", "UISwitch", "UIKit.UISwitch", "UIKit"),
    ("UIKit", "UISlider", "UIKit.UISlider", "UIKit"),
    ("UIKit", "UIActivityIndicatorView", "UIKit.UIActivityIndicatorView", "UIKit"),
    ("UIKit", "UIStackView", "UIKit.UIStackView", "UIKit"),
    ("UIKit", "UIImageView", "UIKit.UIImageView", "UIKit"),
    ("UIKit", "UIGestureRecognizer", "UIKit.UIGestureRecognizer", "UIKit"),
    ("UIKit", "UITapGestureRecognizer", "UIKit.UITapGestureRecognizer", "UIKit"),
    ("UIKit", "UIPanGestureRecognizer", "UIKit.UIPanGestureRecognizer", "UIKit"),
    ("UIKit", "UILayoutPriority", "UIKit.UILayoutPriority", "UIKit"),
    ("UIKit", "NSLayoutConstraint", "UIKit.NSLayoutConstraint", "UIKit"),
    ("UIKit", "NSLayoutConstraint.Axis", "UIKit.NSLayoutConstraint.Axis", "UIKit"),
    ("UIKit", "NSLayoutConstraint.Attribute", "UIKit.NSLayoutConstraint.Attribute", "UIKit"),
    ("UIKit", "NSLayoutConstraint.Relation", "UIKit.NSLayoutConstraint.Relation", "UIKit"),
    ("UIKit", "UIBezierPath", "UIKit.UIBezierPath", "UIKit"),
    ("UIKit", "UIBlurEffect", "UIKit.UIBlurEffect", "UIKit"),
    ("UIKit", "UIBlurEffect.Style", "UIKit.UIBlurEffect.Style", "UIKit"),
    # Dispatch / Combine / Observation / System Frameworks (54)
    ("Dispatch", "DispatchTime", "Dispatch.DispatchTime", "Dispatch"),
    ("Dispatch", "DispatchWallTime", "Dispatch.DispatchWallTime", "Dispatch"),
    ("Dispatch", "DispatchQoS", "Dispatch.DispatchQoS", "Dispatch"),
    ("Dispatch", "DispatchQoS.QoSClass", "Dispatch.DispatchQoS.QoSClass", "Dispatch"),
    ("Dispatch", "DispatchTimeInterval", "Dispatch.DispatchTimeInterval", "Dispatch"),
    ("Dispatch", "DispatchQueue", "Dispatch.DispatchQueue", "Dispatch"),
    ("Dispatch", "DispatchGroup", "Dispatch.DispatchGroup", "Dispatch"),
    ("Dispatch", "DispatchSemaphore", "Dispatch.DispatchSemaphore", "Dispatch"),
    ("Dispatch", "DispatchWorkItem", "Dispatch.DispatchWorkItem", "Dispatch"),
    ("Dispatch", "DispatchData", "Dispatch.DispatchData", "Dispatch"),
    ("Combine", "AnyCancellable", "Combine.AnyCancellable", "Combine"),
    ("Combine", "Subscribers.Demand", "Combine.Subscribers.Demand", "Combine"),
    ("Combine", "Subscribers.Completion<Error>", "Combine.Subscribers.Completion<any Swift.Error>", "Combine"),
    ("Observation", "ObservationRegistrar", "Observation.ObservationRegistrar", "Observation"),
    ("UniformTypeIdentifiers", "UTType", "UniformTypeIdentifiers.UTType", "UniformTypeIdentifiers"),
    ("CoreMedia", "CMTime", "CoreMedia.CMTime", "CoreMedia"),
    ("CoreMedia", "CMTimeRange", "CoreMedia.CMTimeRange", "CoreMedia"),
    ("CoreMedia", "CMTimeMapping", "CoreMedia.CMTimeMapping", "CoreMedia"),
    ("CoreMedia", "CMTimeFlags", "CoreMedia.CMTimeFlags", "CoreMedia"),
    ("CoreMedia", "CMVideoDimensions", "CoreMedia.CMVideoDimensions", "CoreMedia"),
    ("CoreText", "CTFont", "CoreText.CTFont", "CoreText"),
    ("CoreText", "CTLine", "CoreText.CTLine", "CoreText"),
    ("CoreText", "CTFrame", "CoreText.CTFrame", "CoreText"),
    ("CoreText", "CTFramesetter", "CoreText.CTFramesetter", "CoreText"),
    ("CoreText", "CTTextAlignment", "CoreText.CTTextAlignment", "CoreText"),
    ("CoreText", "CTLineBreakMode", "CoreText.CTLineBreakMode", "CoreText"),
    ("CryptoKit", "SHA256", "CryptoKit.SHA256", "CryptoKit"),
    ("CryptoKit", "SHA256.Digest", "CryptoKit.SHA256.Digest", "CryptoKit"),
    ("CryptoKit", "SHA512.Digest", "CryptoKit.SHA512.Digest", "CryptoKit"),
    ("CryptoKit", "SymmetricKey", "CryptoKit.SymmetricKey", "CryptoKit"),
    ("CryptoKit", "AES.GCM.Nonce", "CryptoKit.AES.GCM.Nonce", "CryptoKit"),
    ("CryptoKit", "AES.GCM.SealedBox", "CryptoKit.AES.GCM.SealedBox", "CryptoKit"),
    ("Network", "NWEndpoint", "Network.NWEndpoint", "Network"),
    ("Network", "NWEndpoint.Port", "Network.NWEndpoint.Port", "Network"),
    ("Network", "NWInterface.InterfaceType", "Network.NWInterface.InterfaceType", "Network"),
    ("Network", "NWPath", "Network.NWPath", "Network"),
    ("Network", "NWPath.Status", "Network.NWPath.Status", "Network"),
    ("Network", "NWConnection", "Network.NWConnection", "Network"),
    ("Network", "NWConnection.State", "Network.NWConnection.State", "Network"),
    ("Network", "NWParameters", "Network.NWParameters", "Network"),
    ("StoreKit", "Transaction", "StoreKit.Transaction", "StoreKit"),
    ("StoreKit", "Product", "StoreKit.Product", "StoreKit"),
    ("StoreKit", "Product.ProductType", "StoreKit.Product.ProductType", "StoreKit"),
    ("StoreKit", "Product.SubscriptionPeriod", "StoreKit.Product.SubscriptionPeriod", "StoreKit"),
    ("StoreKit", "Product.SubscriptionInfo", "StoreKit.Product.SubscriptionInfo", "StoreKit"),
    ("StoreKit", "VerificationResult<Transaction>", "StoreKit.VerificationResult<StoreKit.Transaction>", "StoreKit"),
    ("AVFoundation", "AVLayerVideoGravity", "AVFoundation.AVLayerVideoGravity", "AVFoundation"),
    ("AVFoundation", "AVPlayer", "AVFoundation.AVPlayer", "AVFoundation"),
    ("AVFoundation", "AVPlayerItem", "AVFoundation.AVPlayerItem", "AVFoundation"),
    ("AVFoundation", "AVURLAsset", "AVFoundation.AVURLAsset", "AVFoundation"),
    ("AVFoundation", "AVCaptureDevice", "AVFoundation.AVCaptureDevice", "AVFoundation"),
    ("AVFoundation", "AVCaptureSession", "AVFoundation.AVCaptureSession", "AVFoundation"),
    ("UserNotifications", "UNAuthorizationOptions", "UserNotifications.UNAuthorizationOptions", "UserNotifications"),
    ("UserNotifications", "UNAuthorizationStatus", "UserNotifications.UNAuthorizationStatus", "UserNotifications"),
    ("UserNotifications", "UNNotificationSettings", "UserNotifications.UNNotificationSettings", "UserNotifications"),
    ("UserNotifications", "UNNotificationContent", "UserNotifications.UNNotificationContent", "UserNotifications"),
    ("UserNotifications", "UNMutableNotificationContent", "UserNotifications.UNMutableNotificationContent", "UserNotifications"),
    ("UserNotifications", "UNNotificationRequest", "UserNotifications.UNNotificationRequest", "UserNotifications"),
    ("UserNotifications", "UNUserNotificationCenter", "UserNotifications.UNUserNotificationCenter", "UserNotifications"),
    ("WidgetKit", "WidgetFamily", "WidgetKit.WidgetFamily", "WidgetKit"),
    ("WidgetKit", "TimelineReloadPolicy", "WidgetKit.TimelineReloadPolicy", "WidgetKit"),
    ("os", "Logger", "os.Logger", "os"),
    ("os", "OSLogType", "os.OSLogType", "os"),
    ("PhotosUI", "PHPickerFilter", "PhotosUI.PHPickerFilter", "PhotosUI"),
    ("PhotosUI", "PHPickerConfiguration", "PhotosUI.PHPickerConfiguration", "PhotosUI"),
    ("PhotosUI", "PHPickerResult", "PhotosUI.PHPickerResult", "PhotosUI"),
    ("AuthenticationServices", "ASAuthorizationAppleIDCredential", "AuthenticationServices.ASAuthorizationAppleIDCredential", "AuthenticationServices"),
    ("AuthenticationServices", "ASWebAuthenticationSession", "AuthenticationServices.ASWebAuthenticationSession", "AuthenticationServices"),
]

CURATED_ABI_ENTRIES: List[Tuple[str, str, int]] = [
    # SwiftUI.Text
    ("SwiftUI.Text.init", "_$s7SwiftUI4TextVyACxcSyRzlufC", ABI_INIT),
    ("SwiftUI.Text.init(_:)", "_$s7SwiftUI4TextVyACxcSyRzlufC", ABI_INIT),
    ("SwiftUI.Text.init(verbatim:)", "_$s7SwiftUI4TextV8verbatimACSS_tcfC", ABI_INIT),
    ("SwiftUI.Text.metadata", "_$s7SwiftUI4TextVN", ABI_NOMINAL),
    ("SwiftUI.Text.descriptor", "_$s7SwiftUI4TextVMn", ABI_DESCRIPTOR),
    ("SwiftUI.Text.accessor", "_$s7SwiftUI4TextVMa", ABI_ACCESSOR),
    ("SwiftUI.Text.View.conformance", "_$s7SwiftUI4TextVAA4ViewAAMc", ABI_CONFORMANCE),
    ("SwiftUI.Text.View.witness", "_$s7SwiftUI4TextVAA4ViewAAWP", ABI_PROTO_WITNESS),
    # SwiftUI.Button
    ("SwiftUI.Button.init", "_$s7SwiftUI6ButtonV6action5labelACyxGyyc_xyXEtcfC", ABI_INIT),
    ("SwiftUI.Button.descriptor", "_$s7SwiftUI6ButtonVMn", ABI_DESCRIPTOR),
    ("SwiftUI.Button.accessor", "_$s7SwiftUI6ButtonVMa", ABI_ACCESSOR),
    ("SwiftUI.Button.View.conformance", "_$s7SwiftUI6ButtonVyxGAA4ViewAAMc", ABI_CONFORMANCE),
    # SwiftUI.VStack
    ("SwiftUI.VStack.descriptor", "_$s7SwiftUI6VStackVMn", ABI_DESCRIPTOR),
    ("SwiftUI.VStack.accessor", "_$s7SwiftUI6VStackVMa", ABI_ACCESSOR),
    # SwiftUI.State
    ("SwiftUI.State.init", "_$s7SwiftUI5StateV12wrappedValueACyxGx_tcfC", ABI_INIT),
    ("SwiftUI.State.wrappedValue.get", "_$s7SwiftUI5StateV12wrappedValuexvg", ABI_GETTER),
    ("SwiftUI.State.wrappedValue.set", "_$s7SwiftUI5StateV12wrappedValuexvs", ABI_SETTER),
    ("SwiftUI.State.projectedValue.get", "_$s7SwiftUI5StateV14projectedValueAA7BindingVyxGvg", ABI_GETTER),
    ("SwiftUI.State.descriptor", "_$s7SwiftUI5StateVMn", ABI_DESCRIPTOR),
    ("SwiftUI.State.accessor", "_$s7SwiftUI5StateVMa", ABI_ACCESSOR),
    # SwiftUI.View / App
    ("SwiftUI.View.descriptor", "_$s7SwiftUI4ViewMp", ABI_PROTO_DESC),
    ("SwiftUI.View.base", "_$s7SwiftUI4ViewTL", ABI_PROTO_BASE),
    ("SwiftUI.App.descriptor", "_$s7SwiftUI3AppMp", ABI_PROTO_DESC),
    ("SwiftUI.App.main", "_$s7SwiftUI3AppPAAE4mainyyFZ", ABI_FUNC),
    # Swift core
    ("Swift.String.metadata", "_$sSSN", ABI_NOMINAL),
    ("Swift.String.descriptor", "_$sSSMn", ABI_DESCRIPTOR),
    ("Swift.String.accessor", "_$sSSMa", ABI_ACCESSOR),
    ("Swift.Int.metadata", "_$sSiN", ABI_NOMINAL),
    ("Swift.Int.descriptor", "_$sSiMn", ABI_DESCRIPTOR),
    ("Swift.Int.accessor", "_$sSiMa", ABI_ACCESSOR),
    # CoreGraphics
    ("CoreGraphics.CGFloat.metadata", "_$s12CoreGraphics7CGFloatVN", ABI_NOMINAL),
    ("CoreGraphics.CGFloat.descriptor", "_$s12CoreGraphics7CGFloatVMn", ABI_DESCRIPTOR),
    ("CoreGraphics.CGFloat.accessor", "_$s12CoreGraphics7CGFloatVMa", ABI_ACCESSOR),
    # Foundation
    ("Foundation.Date.descriptor", "_$s10Foundation4DateVMn", ABI_DESCRIPTOR),
    ("Foundation.Date.accessor", "_$s10Foundation4DateVMa", ABI_ACCESSOR),
    ("Foundation.URL.descriptor", "_$s10Foundation3URLVMn", ABI_DESCRIPTOR),
    ("Foundation.URL.accessor", "_$s10Foundation3URLVMa", ABI_ACCESSOR),
    # Combine
    ("Combine.Published.descriptor", "_$s7Combine9PublishedVMn", ABI_DESCRIPTOR),
    ("Combine.Published.accessor", "_$s7Combine9PublishedVMa", ABI_ACCESSOR),
    # Observation
    ("Observation.Observable.descriptor", "_$s11Observation10ObservableMp", ABI_PROTO_DESC),
    # StoreKit
    ("StoreKit.Product.descriptor", "_$s8StoreKit7ProductVMn", ABI_DESCRIPTOR),
    ("StoreKit.Product.accessor", "_$s8StoreKit7ProductVMa", ABI_ACCESSOR),
]


def fnv1a_bytes(data: bytes, h: int = 14695981039346656037) -> int:
    for b in data:
        h ^= b
        h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def hash_str(s: str) -> int:
    return fnv1a_bytes(s.encode("utf-8"))


def hash_idx_name(idx: int, name: str) -> int:
    h = fnv1a_bytes(struct.pack("<I", idx))
    h = fnv1a_bytes(b"\x00", h)
    return fnv1a_bytes(name.encode("utf-8"), h)


def next_pow2(n: int) -> int:
    cap = 16
    target = max(n * 2, 16)
    while cap < target:
        cap <<= 1
    return cap


def align_up(v: int, align: int = 8) -> int:
    return (v + align - 1) & ~(align - 1)


def compact_ws(s: str) -> str:
    return " ".join(s.split())


class StrTab:
    def __init__(self) -> None:
        self.buf = bytearray(b"\x00")
        self.map: Dict[str, int] = {"": 0}

    def intern(self, s: str) -> int:
        if not s:
            return 0
        off = self.map.get(s)
        if off is not None:
            return off
        off = len(self.buf)
        self.buf.extend(s.encode("utf-8"))
        self.buf.append(0)
        self.map[s] = off
        return off


@dataclass
class MemberRec:
    mod: str
    name: str
    kind: int
    flags: int = 0
    sig: str = ""
    param_labels: str = ""
    param_types: str = ""
    return_type: str = ""
    generic_params: str = ""
    avail_ios: str = ""


@dataclass
class TypeRec:
    mod: str
    name: str
    full_name: str
    kind: int
    flags: int = 0
    orig_mod: str = ""
    generic_params: str = ""
    conformances: List[str] = field(default_factory=list)
    underlying_type: str = ""
    avail_ios: str = ""
    members: List[MemberRec] = field(default_factory=list)
    _member_dedup: Set[Tuple] = field(default_factory=set)

    def add_conformance(self, c: str) -> None:
        c = c.strip()
        if not c or c.startswith("~") or c.startswith("@"):
            return
        if c not in self.conformances:
            self.conformances.append(c)

    def add_member(self, m: MemberRec) -> None:
        key = (m.name, m.kind, m.flags & (MFLAG_STATIC | MFLAG_CLASS_MEMBER), m.param_labels, m.param_types, m.return_type)
        if key in self._member_dedup:
            return
        self._member_dedup.add(key)
        self.members.append(m)


@dataclass
class FuncRec:
    mod: str
    name: str
    flags: int = 0
    sig: str = ""
    param_labels: str = ""
    param_types: str = ""
    return_type: str = ""
    generic_params: str = ""
    avail_ios: str = ""
    mangled_sym: str = ""
    verified: int = 0


@dataclass
class ObjcPropRec:
    name: str
    prop_type: str
    getter: str
    setter: str
    flags: int = 0


@dataclass
class ObjcSelRec:
    name: str
    ret_type: str
    sig: str
    flags: int = 0


@dataclass
class ObjcClassRec:
    mod: str
    name: str
    super_name: str = ""
    protocols: List[str] = field(default_factory=list)
    flags: int = 0
    props: Dict[str, ObjcPropRec] = field(default_factory=dict)
    sels: Dict[str, ObjcSelRec] = field(default_factory=dict)

    def add_protocol(self, p: str) -> None:
        p = p.strip()
        if p and p not in self.protocols:
            self.protocols.append(p)

    def add_prop(self, pr: ObjcPropRec) -> None:
        existing = self.props.get(pr.name)
        if existing is None or (not existing.prop_type and pr.prop_type):
            self.props[pr.name] = pr

    def add_sel(self, sr: ObjcSelRec) -> None:
        existing = self.sels.get(sr.name)
        if existing is None:
            self.sels[sr.name] = sr
        else:
            # Prefer explicit method declaration over synthesized property accessor
            if (existing.flags & (SFLAG_GETTER | SFLAG_SETTER)) and not (sr.flags & (SFLAG_GETTER | SFLAG_SETTER)):
                self.sels[sr.name] = sr


@dataclass
class ModuleRec:
    name: str
    reexports: List[str] = field(default_factory=list)

    def add_reexport(self, dep: str) -> None:
        if dep and dep != self.name and dep not in self.reexports:
            self.reexports.append(dep)


# Regexes for .swiftinterface parsing
RE_MOD_SELECTOR = re.compile(r"([A-Za-z_][A-Za-z0-9_]*)::")
RE_EXPORTED_IMPORT = re.compile(r"^\s*@_exported\s+(?:public\s+)?import\s+([A-Za-z_][A-Za-z0-9_]*)")
RE_AVAIL_IOS = re.compile(r"iOS\s+(\d+(?:\.\d+)*)")
RE_ORIG_DEF = re.compile(r'@_originallyDefinedIn\s*\(\s*module\s*:\s*"([^"]+)"([^)]*)\)')
RE_TYPE_DECL = re.compile(
    r"\b(?:(open|public|internal|package|fileprivate|private)\s+)?(struct|enum|class|protocol|actor|typealias)\s+"
    r"(`?[A-Za-z_][A-Za-z0-9_]*`?)\s*"
)
RE_EXT_DECL = re.compile(r"^\s*extension\s+([A-Za-z_][A-Za-z0-9_.]*)")
RE_INIT_DECL = re.compile(r"\binit([?!])?\s*(<[^>]*>)?\s*\(")
RE_FUNC_DECL = re.compile(r"\bfunc\s+(`?[A-Za-z_][A-Za-z0-9_]*`?|[^\s<(]+)\s*")
RE_VAR_DECL = re.compile(r"\b(var|let)\s+(`?[A-Za-z_][A-Za-z0-9_]*`?)\s*:\s*(.+)$")
RE_SUBSCRIPT_DECL = re.compile(r"\bsubscript\s*(<[^>]*>)?\s*\(")
RE_CASE_DECL = re.compile(r"^\s*(?:indirect\s+)?case\s+(.+)$")

# Regexes for C / ObjC header parsing
RE_HEADER_IMPORT = re.compile(r"^\s*#\s*(?:import|include)\s*<([A-Za-z_][A-Za-z0-9_]*)/", re.M)
RE_OBJC_INTERFACE = re.compile(
    r"^\s*@interface\s+([A-Za-z_][A-Za-z0-9_]*)\s*"
    r"(?:\(\s*([A-Za-z0-9_]*)\s*\))?\s*"
    r"(?::\s*([A-Za-z_][A-Za-z0-9_]*))?\s*"
    r"(?:<([^>]+)>)?"
)
RE_OBJC_PROTOCOL = re.compile(r"^\s*@protocol\s+([A-Za-z_][A-Za-z0-9_]*)\s*(?:<([^>]+)>)?")
RE_OBJC_SEL_PART = re.compile(r"([A-Za-z_][A-Za-z0-9_]*)\s*:")
RE_OBJC_PROP = re.compile(r"^\s*@property\s*(?:\(([^)]*)\))?\s*(.+?)\s*;")
RE_C_STRUCT = re.compile(r"^\s*(?:typedef\s+)?struct\s+(?:[A-Z0-9_]+\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*\{")
RE_C_TYPEDEF_STRUCT_START = re.compile(r"^\s*typedef\s+struct\b")
RE_C_TYPEDEF_STRUCT_END = re.compile(r"^\}\s*([A-Za-z_][A-Za-z0-9_]*)\s*(?:;|[A-Z])")
RE_C_TYPEDEF_SCALAR = re.compile(r"^\s*typedef\s+[A-Za-z0-9_\s\*]+\s+([A-Z][A-Za-z0-9_]*)\s*;")
RE_C_ENUM = re.compile(r"^\s*typedef\s+(?:CF_ENUM|CF_OPTIONS|NS_ENUM|NS_OPTIONS|CF_CLOSED_ENUM|NS_CLOSED_ENUM)\s*\([^,]+,\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)")

# Regex to strip common Apple header macros/attributes inside declarations
RE_HDR_MACRO_STRIP = re.compile(
    r"\b(?:API_AVAILABLE|API_DEPRECATED|API_DEPRECATED_WITH_REPLACEMENT|API_UNAVAILABLE|"
    r"NS_AVAILABLE_IOS|NS_AVAILABLE|NS_DEPRECATED_IOS|NS_DEPRECATED|NS_SWIFT_NAME|"
    r"NS_SWIFT_UNAVAILABLE|NS_EXTENSION_UNAVAILABLE_IOS|NS_EXTENSION_UNAVAILABLE|"
    r"NS_REQUIRES_NIL_TERMINATION|NS_FORMAT_FUNCTION|NS_ASSUME_NONNULL_BEGIN|"
    r"NS_ASSUME_NONNULL_END|OBJC_AVAILABLE|OBJC_DEPRECATED|OBJC_SWIFT_UNAVAILABLE|"
    r"CF_SWIFT_NAME|CG_AVAILABLE_STARTING|CG_AVAILABLE_BUT_DEPRECATED|__attribute__|"
    r"NS_SWIFT_ASYNC_NAME|NS_SWIFT_ASYNC|NS_SWIFT_NONISOLATED|NS_SWIFT_UI_ACTOR|"
    r"NS_TYPED_ENUM|NS_TYPED_EXTENSIBLE_ENUM|NS_STRING_ENUM|NS_EXTENSIBLE_STRING_ENUM|"
    r"CF_TYPED_ENUM|CF_TYPED_EXTENSIBLE_ENUM|CF_STRING_ENUM|CF_EXTENSIBLE_STRING_ENUM|"
    r"NS_SWIFT_SENDABLE|NS_SWIFT_NONSENDABLE|"
    r"UIKIT_EXTERN|FOUNDATION_EXPORT|CORELOCATION_EXPORT|MAPKIT_EXTERN|AVF_EXPORT|"
    r"API_AVAILABLE_BEGIN|API_AVAILABLE_END|__TVOS_PROHIBITED|__WATCHOS_PROHIBITED|"
    r"NS_DESIGNATED_INITIALIZER|NS_UNAVAILABLE|NS_REFINED_FOR_SWIFT|OBJC_DESIGNATED_INITIALIZER|"
    r"IBAction|IBOutlet|NS_RETURNS_RETAINED|NS_RETURNS_NOT_RETAINED|NS_RETURNS_INNER_POINTER|"
    r"NS_CONSUMED|NS_CONSUMES_SELF|CF_RETURNS_RETAINED|CF_RETURNS_NOT_RETAINED|"
    r"NS_NOESCAPE|NS_HEADER_AUDIT_BEGIN|NS_HEADER_AUDIT_END|OBJC_REQUIRES_SUPER)\b"
)
RE_BLOCK_COMMENT = re.compile(r"/\*.*?\*/", re.S)
RE_LINE_COMMENT = re.compile(r"//[^\n]*")


def strip_c_comments(text: str) -> str:
    text = RE_BLOCK_COMMENT.sub("", text)
    return RE_LINE_COMMENT.sub("", text)


def strip_macro_calls(s: str) -> str:
    """Remove Apple availability/annotation macros (with balanced parens if present)."""
    out: List[str] = []
    pos = 0
    n = len(s)
    while pos < n:
        m = RE_HDR_MACRO_STRIP.search(s, pos)
        if not m:
            out.append(s[pos:])
            break
        out.append(s[pos:m.start()])
        end = m.end()
        j = end
        while j < n and s[j].isspace():
            j += 1
        if j < n and s[j] == "(":
            _, end = extract_balanced(s, j, "(", ")")
        pos = end
    return "".join(out)


def norm_selectors(s: str) -> str:
    return RE_MOD_SELECTOR.sub(r"\1.", s)


def strip_backticks(s: str) -> str:
    return s.strip("`")


def extract_balanced(text: str, start: int, open_ch: str, close_ch: str) -> Tuple[str, int]:
    if start >= len(text) or text[start] != open_ch:
        return "", start
    depth = 0
    i = start
    n = len(text)
    while i < n:
        c = text[i]
        if c == open_ch:
            depth += 1
        elif c == close_ch:
            depth -= 1
            if depth == 0:
                return text[start + 1:i], i + 1
        i += 1
    return text[start + 1:], n


def split_top_level(s: str, sep: str = ",") -> List[str]:
    parts: List[str] = []
    depth = 0
    cur: List[str] = []
    for c in s:
        if c in "(<[{":
            depth += 1
        elif c in ")>]}":
            if depth > 0:
                depth -= 1
        elif c == sep and depth == 0:
            parts.append("".join(cur).strip())
            cur = []
            continue
        cur.append(c)
    tail = "".join(cur).strip()
    if tail:
        parts.append(tail)
    return parts


def strip_attributes_prefix(line: str) -> Tuple[str, str]:
    attrs: List[str] = []
    i = 0
    n = len(line)
    while i < n:
        while i < n and line[i].isspace():
            i += 1
        if i < n and line[i] == "@":
            start = i
            i += 1
            while i < n and (line[i].isalnum() or line[i] in "_."):
                i += 1
            if i < n and line[i] == "(":
                _, i = extract_balanced(line, i, "(", ")")
            attrs.append(line[start:i])
        else:
            break
    return " ".join(attrs), line[i:].strip()


def parse_params(params_str: str) -> Tuple[str, str, str]:
    """Parse Swift parameter list into (colon labels, semicolon types, compact sig)."""
    if not params_str.strip():
        return "", "", "()"
    labels: List[str] = []
    types: List[str] = []
    sig_parts: List[str] = []
    for p in split_top_level(params_str, ","):
        p = p.strip()
        if not p:
            continue
        _, p = strip_attributes_prefix(p)
        if not p:
            continue
        depth = 0
        eq_pos = -1
        for i, c in enumerate(p):
            if c in "(<[{":
                depth += 1
            elif c in ")>]}":
                if depth > 0:
                    depth -= 1
            elif c == "=" and depth == 0:
                eq_pos = i
                break
        if eq_pos != -1:
            p = p[:eq_pos].strip()
        depth = 0
        col_pos = -1
        for i, c in enumerate(p):
            if c in "(<[{":
                depth += 1
            elif c in ")>]}":
                if depth > 0:
                    depth -= 1
            elif c == ":" and depth == 0:
                col_pos = i
                break
        if col_pos == -1:
            continue
        lhs = p[:col_pos].strip().split()
        label = strip_backticks(lhs[0]) if lhs else "_"
        rhs = compact_ws(p[col_pos + 1:])
        labels.append(label + ":")
        types.append(rhs)
        sig_parts.append(f"{label}: {rhs}")
    return "".join(labels), ";".join(types), "(" + ", ".join(sig_parts) + ")"


def format_sig(param_sig: str, rtype: str, flags: int) -> str:
    parts = [param_sig]
    if flags & MFLAG_ASYNC:
        parts.append("async")
    if flags & MFLAG_RETHROWS:
        parts.append("rethrows")
    elif flags & MFLAG_THROWING:
        parts.append("throws")
    if rtype and rtype != "Void":
        parts.append("-> " + rtype)
    return " ".join(parts)


def extract_avail_ios(attr_text: str) -> str:
    for m in re.finditer(r"@available\s*\(([^)]+)\)", attr_text):
        mi = RE_AVAIL_IOS.search(m.group(1))
        if mi:
            return mi.group(1)
    return ""


def extract_orig_mod(attr_text: str) -> str:
    best = ""
    for m in RE_ORIG_DEF.finditer(attr_text):
        mod, rest = m.group(1), m.group(2)
        if "iOS" in rest or ("macOS" not in rest and "tvOS" not in rest and "watchOS" not in rest):
            return mod
        if not best:
            best = mod
    return best


def eval_if_cond(cond: str) -> Optional[bool]:
    c = cond.strip()
    if c == "false":
        return False
    if c == "true":
        return True
    for bad in (
        "os(macOS)", "os(Linux)", "os(Windows)", "os(tvOS)", "os(watchOS)",
        "os(visionOS)", "os(FreeBSD)", "os(Android)", "os(WASI)",
        "arch(x86_64)", "arch(i386)", "arch(arm)", "arch(wasm32)",
    ):
        if bad in c and "||" not in c:
            return False
    if re.search(r"\bcompiler\s*\(<\s*(?:[0-5]\.|6\.[0-3])\)", c) and "||" not in c:
        return False
    if re.search(r"\bswift\s*\(<\s*(?:[0-4]\.|5\.[0-9])\)", c) and "||" not in c:
        return False
    return None


def count_braces_delta(line: str) -> int:
    delta = 0
    in_str = False
    esc = False
    i = 0
    n = len(line)
    while i < n:
        c = line[i]
        if in_str:
            if esc:
                esc = False
            elif c == "\\":
                esc = True
            elif c == '"':
                in_str = False
        else:
            if c == "/" and i + 1 < n and line[i + 1] == "/":
                break
            if c == '"':
                in_str = True
            elif c == "{":
                delta += 1
            elif c == "}":
                delta -= 1
        i += 1
    return delta


def parse_objc_method_decl(decl: str) -> Optional[Tuple[bool, str, str, str]]:
    """Parse an ObjC method declaration '- (void)foo:(id)a bar:(int)b;'.

    Returns (is_class, selector, ret_type, sig) or None.
    """
    s = strip_macro_calls(decl).strip()
    if not s or s[0] not in "-+":
        return None
    is_class = (s[0] == "+")
    rest = s[1:].lstrip()
    if rest.endswith(";"):
        rest = rest[:-1].strip()
    ret_type = "id"
    if rest.startswith("("):
        ret_inner, end_pos = extract_balanced(rest, 0, "(", ")")
        ret_type = compact_ws(ret_inner)
        rest = rest[end_pos:].strip()
    if not rest:
        return None

    # Strip any trailing C varargs or attributes
    # If there is no ':', it is a zero-arg selector (first identifier).
    if ":" not in rest:
        m = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)", rest)
        if not m:
            return None
        sel = m.group(1)
        sig = f"{'+' if is_class else '-'} ({ret_type}){sel}"
        return is_class, sel, ret_type, sig

    # Walk selector parts: `label:(type)paramName`
    sel_parts: List[str] = []
    sig_parts: List[str] = []
    i = 0
    n = len(rest)
    while i < n:
        while i < n and rest[i].isspace():
            i += 1
        if i >= n:
            break
        if rest[i] == ",":
            break
        m = re.match(r"([A-Za-z_][A-Za-z0-9_]*)?\s*:", rest[i:])
        if not m:
            break
        label = m.group(1) or ""
        sel_parts.append(label + ":")
        i += m.end()
        while i < n and rest[i].isspace():
            i += 1
        ptype = "id"
        if i < n and rest[i] == "(":
            pt_inner, i = extract_balanced(rest, i, "(", ")")
            ptype = compact_ws(pt_inner)
        while i < n and rest[i].isspace():
            i += 1
        # Skip parameter variable name
        mp = re.match(r"[A-Za-z_][A-Za-z0-9_]*", rest[i:])
        if mp:
            i += mp.end()
        sig_parts.append(f"{label}:({ptype})")

    if not sel_parts:
        return None
    sel = "".join(sel_parts)
    sig = f"{'+' if is_class else '-'} ({ret_type}){' '.join(sig_parts)}"
    return is_class, sel, ret_type, sig


def parse_objc_property_decl(decl: str) -> Optional[ObjcPropRec]:
    s = strip_macro_calls(decl).strip()
    m = RE_OBJC_PROP.match(s)
    if not m:
        return None
    attrs_raw = m.group(1) or ""
    body = compact_ws(m.group(2))
    if not body:
        return None

    flags = 0
    getter = ""
    setter = ""
    for a in split_top_level(attrs_raw, ","):
        a = a.strip()
        if a == "readonly":
            flags |= PFLAG_READONLY
        elif a == "class":
            flags |= PFLAG_CLASS
        elif a == "copy":
            flags |= PFLAG_COPY
        elif a in ("strong", "retain"):
            flags |= PFLAG_STRONG
        elif a == "weak":
            flags |= PFLAG_WEAK
        elif a == "assign":
            flags |= PFLAG_ASSIGN
        elif a == "nonatomic":
            flags |= PFLAG_NONATOMIC
        elif a == "nullable" or a == "null_resettable":
            flags |= PFLAG_NULLABLE
        elif a.startswith("getter="):
            getter = a[7:].strip()
        elif a.startswith("setter="):
            setter = a[7:].strip()

    # Handle block property syntax: `void (^name)(args)`
    mb = re.search(r"\(\s*\^\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)", body)
    if mb:
        pname = mb.group(1)
        ptype = body
    else:
        mn = re.search(r"([A-Za-z_][A-Za-z0-9_]*)\s*(?:\[[^\]]*\])?\s*$", body)
        if not mn:
            return None
        pname = mn.group(1)
        ptype = compact_ws(body[:mn.start()].rstrip())
        if "nullable" in ptype:
            flags |= PFLAG_NULLABLE

    if not getter:
        getter = pname
    if not setter and not (flags & PFLAG_READONLY):
        setter = "set" + pname[0].upper() + pname[1:] + ":"

    return ObjcPropRec(name=pname, prop_type=ptype, getter=getter, setter=setter, flags=flags)


def parse_tbd_exports(tbd_path: Path) -> Tuple[Set[str], Set[str]]:
    """Extract (symbols, objc_classes) from a tapi-tbd file."""
    syms: Set[str] = set()
    objc_classes: Set[str] = set()
    try:
        text = tbd_path.read_text(errors="replace")
    except OSError:
        return syms, objc_classes

    # Parse bracketed YAML lists under symbols: [ ... ] and objc-classes: [ ... ]
    for kind, target in (("symbols", syms), ("objc-classes", objc_classes)):
        pat = re.compile(rf"\b{kind}\s*:\s*\[([^\]]*)\]", re.S)
        for m in pat.finditer(text):
            body = m.group(1)
            for tok in body.split(","):
                t = tok.strip().strip("'\"")
                if t and not t.startswith("$ld$"):
                    target.add(t)
    return syms, objc_classes


class SdkFullBuilder:
    def __init__(self, sdk_path: Path, sdk_ver: str, swift_ver: str) -> None:
        self.sdk_path = sdk_path
        self.sdk_ver = sdk_ver
        self.swift_ver = swift_ver
        self.modules: Dict[str, ModuleRec] = {}
        self.types: Dict[Tuple[str, str], TypeRec] = {}
        self.funcs: List[FuncRec] = []
        self._func_dedup: Set[Tuple] = set()
        self.objc_classes: Dict[str, ObjcClassRec] = {}
        self.tbd_syms: Set[str] = set()
        self.tbd_objc_classes: Set[str] = set()
        self.tbd_sym_to_dylib: Dict[str, str] = {}
        self.parsed_headers_mods: Set[str] = set()
        self.parsed_si_mods: Set[str] = set()
        self.parsed_tbd_mods: Set[str] = set()

    def ensure_module(self, name: str) -> ModuleRec:
        m = self.modules.get(name)
        if m is None:
            m = ModuleRec(name=name)
            self.modules[name] = m
        return m

    def get_or_create_type(self, mod: str, full_name: str, kind: int = TYPE_STRUCT,
                           flags: int = 0, orig_mod: str = "") -> TypeRec:
        key = (mod, full_name)
        t = self.types.get(key)
        if t is None:
            short = full_name.rsplit(".", 1)[-1]
            t = TypeRec(mod=mod, name=short, full_name=full_name, kind=kind,
                        flags=flags, orig_mod=orig_mod)
            self.types[key] = t
        else:
            if kind and t.kind == TYPE_STRUCT and kind != TYPE_STRUCT:
                t.kind = kind
            t.flags |= flags
            if orig_mod and not t.orig_mod:
                t.orig_mod = orig_mod
        return t

    def get_or_create_objc_class(self, mod: str, name: str, is_proto: bool = False) -> ObjcClassRec:
        c = self.objc_classes.get(name)
        if c is None:
            flags = OFLAG_PROTOCOL if is_proto else 0
            c = ObjcClassRec(mod=mod, name=name, flags=flags)
            self.objc_classes[name] = c
        elif is_proto:
            c.flags |= OFLAG_PROTOCOL
        return c

    def add_func(self, f: FuncRec) -> None:
        key = (f.mod, f.name, f.param_labels, f.param_types, f.return_type)
        if key in self._func_dedup:
            return
        self._func_dedup.add(key)
        self.funcs.append(f)

    def find_swiftinterface(self, mod: str) -> Optional[Path]:
        cands = [
            self.sdk_path / f"usr/lib/swift/{mod}.swiftmodule/arm64-apple-ios-simulator.swiftinterface",
            self.sdk_path / f"System/Library/Frameworks/{mod}.framework/Modules/{mod}.swiftmodule/arm64-apple-ios-simulator.swiftinterface",
        ]
        for c in cands:
            if c.is_file():
                return c
        return None

    def find_headers_dir(self, mod: str) -> Optional[Path]:
        if mod == "ObjectiveC":
            p = self.sdk_path / "usr/include/objc"
            return p if p.is_dir() else None
        for root in ("Frameworks", "SubFrameworks"):
            p = self.sdk_path / f"System/Library/{root}/{mod}.framework/Headers"
            if p.is_dir():
                return p
        return None

    def find_tbd(self, mod: str) -> Optional[Tuple[Path, str]]:
        cands = [
            (self.sdk_path / f"System/Library/Frameworks/{mod}.framework/{mod}.tbd",
             f"/System/Library/Frameworks/{mod}.framework/{mod}"),
            (self.sdk_path / f"usr/lib/swift/libswift{mod}.tbd",
             f"/usr/lib/swift/libswift{mod}.dylib"),
            (self.sdk_path / f"usr/lib/lib{mod}.tbd",
             f"/usr/lib/lib{mod}.dylib"),
        ]
        for path, dylib in cands:
            if path.is_file():
                return path, dylib
        return None

    def resolve_extension_target(self, cur_mod: str, raw_target: str) -> Tuple[str, str]:
        target = norm_selectors(raw_target.strip())
        parts = target.split(".")
        if len(parts) >= 2 and parts[0] in self.modules:
            return parts[0], ".".join(parts[1:])
        if (cur_mod, target) in self.types:
            return cur_mod, target
        m = self.modules.get(cur_mod)
        if m:
            for rx in m.reexports:
                if (rx, target) in self.types:
                    return rx, target
        if len(parts) >= 2 and parts[0] in self.parsed_si_mods:
            return parts[0], ".".join(parts[1:])
        return cur_mod, target

    def parse_tbd_for_module(self, mod: str) -> None:
        if mod in self.parsed_tbd_mods:
            return
        self.parsed_tbd_mods.add(mod)
        found = self.find_tbd(mod)
        if not found:
            return
        tbd_path, dylib = found
        syms, ocls = parse_tbd_exports(tbd_path)
        self.tbd_objc_classes.update(ocls)
        for s in syms:
            self.tbd_syms.add(s)
            if s not in self.tbd_sym_to_dylib:
                self.tbd_sym_to_dylib[s] = dylib

    def parse_headers_for_module(self, mod: str) -> List[str]:
        """Parse ObjC/C headers for mod. Returns list of newly discovered backing '_' modules."""
        if mod in self.parsed_headers_mods:
            return []
        hdr_dir = self.find_headers_dir(mod)
        if hdr_dir is None:
            return []
        self.parsed_headers_mods.add(mod)
        mrec = self.ensure_module(mod)
        discovered_backing: List[str] = []

        for hdr in sorted(hdr_dir.glob("*.h")):
            try:
                raw_text = hdr.read_text(errors="replace")
            except OSError:
                continue

            # Detect #import <_BackingMod/...> or SubFrameworks re-exports in headers
            for imp_m in RE_HEADER_IMPORT.finditer(raw_text):
                dep = imp_m.group(1)
                if dep == mod:
                    continue
                is_backing = dep.startswith("_") and (
                    self.sdk_path / f"System/Library/Frameworks/{dep}.framework/Headers"
                ).is_dir()
                is_subfw = (
                    self.sdk_path / f"System/Library/SubFrameworks/{dep}.framework/Headers"
                ).is_dir()
                if is_backing or is_subfw:
                    mrec.add_reexport(dep)
                    if dep not in self.parsed_headers_mods and dep not in discovered_backing:
                        discovered_backing.append(dep)

            text = strip_c_comments(raw_text)
            lines = text.splitlines()

            cur_cls: Optional[ObjcClassRec] = None
            in_category = False
            in_optional = False
            pending_decl = ""
            typedef_struct_depth = 0

            for raw_line in lines:
                line = raw_line.strip()
                if not line:
                    continue

                # Handle continuation of a multi-line @property or - / + method decl
                if pending_decl:
                    pending_decl += " " + line
                    if ";" in line:
                        full = pending_decl.split(";", 1)[0] + ";"
                        pending_decl = ""
                        if cur_cls is not None:
                            if full.startswith("@property"):
                                pr = parse_objc_property_decl(full)
                                if pr:
                                    cur_cls.add_prop(pr)
                                    self._synthesize_prop_sels(cur_cls, pr, in_optional, in_category)
                            elif full[0] in "-+":
                                parsed = parse_objc_method_decl(full)
                                if parsed:
                                    is_cls, sel, rtype, sig = parsed
                                    sflags = 0
                                    if is_cls:
                                        sflags |= SFLAG_CLASS
                                    if in_optional:
                                        sflags |= SFLAG_OPTIONAL
                                    if in_category:
                                        sflags |= SFLAG_CATEGORY
                                    cur_cls.add_sel(ObjcSelRec(name=sel, ret_type=rtype, sig=sig, flags=sflags))
                    elif len(pending_decl) > 1024:
                        pending_decl = ""
                    continue

                # Preprocessor directives (skip)
                if line.startswith("#"):
                    continue

                # @end closes current @interface / @protocol
                if line.startswith("@end"):
                    cur_cls = None
                    in_category = False
                    in_optional = False
                    continue

                if line.startswith("@optional"):
                    in_optional = True
                    continue
                if line.startswith("@required"):
                    in_optional = False
                    continue

                # @interface
                if line.startswith("@interface"):
                    mi = RE_OBJC_INTERFACE.match(line)
                    if mi:
                        cls_name, cat_name, super_name, protos = mi.group(1), mi.group(2), mi.group(3), mi.group(4)
                        is_class_ext = (cat_name == "")
                        in_category = (cat_name is not None and not is_class_ext)
                        in_optional = False
                        cls_rec = self.get_or_create_objc_class(mod, cls_name, is_proto=False)
                        if not in_category and super_name and not cls_rec.super_name:
                            cls_rec.super_name = super_name
                        if protos:
                            for p in protos.split(","):
                                cls_rec.add_protocol(p)
                        cur_cls = cls_rec

                        # Mirror into Swift type table (only primary declaration sets module/super)
                        t = self.get_or_create_type(
                            cls_rec.mod, cls_name, TYPE_CLASS,
                            TFLAG_OBJC | TFLAG_FROM_C_HEADER,
                        )
                        if super_name:
                            t.add_conformance(super_name)
                        if protos:
                            for p in protos.split(","):
                                t.add_conformance(p.strip())
                    continue

                # @protocol
                if line.startswith("@protocol"):
                    if line.rstrip().endswith(";"):
                        continue  # forward declaration
                    mp = RE_OBJC_PROTOCOL.match(line)
                    if mp:
                        pname, protos = mp.group(1), mp.group(2)
                        in_category = False
                        in_optional = False
                        cls_rec = self.get_or_create_objc_class(mod, pname, is_proto=True)
                        if protos:
                            for p in protos.split(","):
                                cls_rec.add_protocol(p)
                        cur_cls = cls_rec

                        t = self.get_or_create_type(
                            cls_rec.mod, pname, TYPE_PROTOCOL,
                            TFLAG_OBJC | TFLAG_FROM_C_HEADER,
                        )
                        if protos:
                            for p in protos.split(","):
                                t.add_conformance(p.strip())
                    continue

                # @property / - / + inside @interface or @protocol
                if cur_cls is not None:
                    if line.startswith("@property"):
                        if ";" in line:
                            pr = parse_objc_property_decl(line.split(";", 1)[0] + ";")
                            if pr:
                                cur_cls.add_prop(pr)
                                self._synthesize_prop_sels(cur_cls, pr, in_optional, in_category)
                        else:
                            pending_decl = line
                        continue
                    if line[0] in "-+" and len(line) > 1 and (line[1].isspace() or line[1] == "("):
                        if ";" in line:
                            parsed = parse_objc_method_decl(line.split(";", 1)[0] + ";")
                            if parsed:
                                is_cls, sel, rtype, sig = parsed
                                sflags = 0
                                if is_cls:
                                    sflags |= SFLAG_CLASS
                                if in_optional:
                                    sflags |= SFLAG_OPTIONAL
                                if in_category:
                                    sflags |= SFLAG_CATEGORY
                                cur_cls.add_sel(ObjcSelRec(name=sel, ret_type=rtype, sig=sig, flags=sflags))
                        else:
                            pending_decl = line
                        continue
                    continue

                # Outside @interface/@protocol: harvest C structs, enums, typedefs (e.g. CGRect, CGFloat, CLLocationCoordinate2D)
                if typedef_struct_depth > 0:
                    typedef_struct_depth += line.count("{") - line.count("}")
                    if typedef_struct_depth <= 0:
                        typedef_struct_depth = 0
                        m_end = RE_C_TYPEDEF_STRUCT_END.match(strip_macro_calls(line).strip())
                        if m_end:
                            sname = m_end.group(1)
                            if sname and not sname.startswith("_"):
                                self.get_or_create_type(mod, sname, TYPE_STRUCT, TFLAG_FROM_C_HEADER | TFLAG_FROZEN)
                    continue
                if RE_C_TYPEDEF_STRUCT_START.match(line) and "{" in line:
                    ms = RE_C_STRUCT.match(line)
                    if ms:
                        sname = ms.group(1)
                        if sname and not sname.startswith("_"):
                            self.get_or_create_type(mod, sname, TYPE_STRUCT, TFLAG_FROM_C_HEADER | TFLAG_FROZEN)
                    d = line.count("{") - line.count("}")
                    if d > 0:
                        typedef_struct_depth = d
                    elif "}" in line:
                        tail = line[line.rfind("}"):]
                        m_end = RE_C_TYPEDEF_STRUCT_END.match(strip_macro_calls(tail).strip())
                        if m_end:
                            sname = m_end.group(1)
                            if sname and not sname.startswith("_"):
                                self.get_or_create_type(mod, sname, TYPE_STRUCT, TFLAG_FROM_C_HEADER | TFLAG_FROZEN)
                    continue
                ms = RE_C_STRUCT.match(line)
                if ms:
                    sname = ms.group(1)
                    if sname and not sname.startswith("_"):
                        self.get_or_create_type(mod, sname, TYPE_STRUCT, TFLAG_FROM_C_HEADER | TFLAG_FROZEN)
                    continue
                me = RE_C_ENUM.match(line)
                if me:
                    ename = me.group(1)
                    if ename and not ename.startswith("_"):
                        self.get_or_create_type(mod, ename, TYPE_ENUM, TFLAG_FROM_C_HEADER)
                    continue
                if line.startswith("typedef "):
                    clean_td = compact_ws(strip_macro_calls(line))
                    mt = RE_C_TYPEDEF_SCALAR.match(clean_td)
                    if mt:
                        tname = mt.group(1)
                        # Avoid polluting with arbitrary ALL_CAPS macros; require mixed case or standard Apple prefixes
                        if tname and (any(c.islower() for c in tname)) and not tname.startswith("_"):
                            if (mod, tname) not in self.types:
                                orig = "CoreGraphics" if (mod == "CoreFoundation" and tname == "CGFloat") else ""
                                self.get_or_create_type(mod, tname, TYPE_STRUCT, TFLAG_FROM_C_HEADER | TFLAG_FROZEN, orig_mod=orig)

        return discovered_backing

    def _synthesize_prop_sels(self, cls: ObjcClassRec, pr: ObjcPropRec,
                              in_optional: bool, in_category: bool) -> None:
        base_flags = 0
        if pr.flags & PFLAG_CLASS:
            base_flags |= SFLAG_CLASS
        if in_optional:
            base_flags |= SFLAG_OPTIONAL
        if in_category:
            base_flags |= SFLAG_CATEGORY
        prefix = "+" if (pr.flags & PFLAG_CLASS) else "-"
        cls.add_sel(ObjcSelRec(
            name=pr.getter,
            ret_type=pr.prop_type,
            sig=f"{prefix} ({pr.prop_type}){pr.getter}",
            flags=base_flags | SFLAG_GETTER,
        ))
        if pr.setter:
            cls.add_sel(ObjcSelRec(
                name=pr.setter,
                ret_type="void",
                sig=f"{prefix} (void){pr.setter}({pr.prop_type})",
                flags=base_flags | SFLAG_SETTER,
            ))

    def parse_swiftinterface(self, mod: str, path: Path) -> List[str]:
        """Parse a .swiftinterface file. Returns newly discovered @_exported modules."""
        if mod in self.parsed_si_mods:
            return []
        self.parsed_si_mods.add(mod)
        mrec = self.ensure_module(mod)
        discovered_reexports: List[str] = []

        text = path.read_text(errors="replace")
        lines = text.splitlines()

        if_stack: List[List[bool]] = []
        scope_stack: List[Tuple[int, str, Optional[TypeRec], bool]] = []
        brace_depth = 0
        pending_attrs: List[str] = []
        in_block_comment = False
        in_accessor_body = False
        accessor_depth = 0

        for raw in lines:
            if in_block_comment:
                end_bc = raw.find("*/")
                if end_bc == -1:
                    continue
                raw = raw[end_bc + 2:]
                in_block_comment = False
            while "/*" in raw:
                st = raw.find("/*")
                en = raw.find("*/", st + 2)
                if en == -1:
                    raw = raw[:st]
                    in_block_comment = True
                    break
                raw = raw[:st] + raw[en + 2:]

            line = raw.strip()
            if not line or line.startswith("//"):
                continue

            if line.startswith("#if "):
                parent_act = all(frame[1] for frame in if_stack) if if_stack else True
                ev = eval_if_cond(line[4:])
                cur_act = parent_act and (ev is not False)
                if_stack.append([parent_act, cur_act, cur_act])
                pending_attrs.clear()
                continue
            if line.startswith("#elseif "):
                if if_stack:
                    fr = if_stack[-1]
                    if fr[2]:
                        fr[1] = False
                    else:
                        ev = eval_if_cond(line[8:])
                        fr[1] = fr[0] and (ev is not False)
                        if fr[1]:
                            fr[2] = True
                pending_attrs.clear()
                continue
            if line == "#else":
                if if_stack:
                    fr = if_stack[-1]
                    fr[1] = fr[0] and (not fr[2])
                    fr[2] = True
                pending_attrs.clear()
                continue
            if line == "#endif":
                if if_stack:
                    if_stack.pop()
                pending_attrs.clear()
                continue
            if if_stack and not all(fr[1] for fr in if_stack):
                continue

            mi = RE_EXPORTED_IMPORT.match(line)
            if mi:
                dep = mi.group(1)
                if dep != mod:
                    mrec.add_reexport(dep)
                    if dep not in discovered_reexports:
                        discovered_reexports.append(dep)
                pending_attrs.clear()
                continue
            if line.startswith("import ") or line.startswith("public import "):
                pending_attrs.clear()
                continue

            if in_accessor_body:
                brace_depth += count_braces_delta(line)
                if brace_depth <= accessor_depth:
                    in_accessor_body = False
                while scope_stack and brace_depth < scope_stack[-1][0]:
                    scope_stack.pop()
                continue

            nline = norm_selectors(line)
            attrs_here, rest = strip_attributes_prefix(nline)
            if attrs_here:
                pending_attrs.append(attrs_here)
            if not rest:
                continue

            if rest.startswith("}"):
                brace_depth += count_braces_delta(rest)
                while scope_stack and brace_depth < scope_stack[-1][0]:
                    scope_stack.pop()
                pending_attrs.clear()
                continue

            all_attrs = " ".join(pending_attrs)
            pending_attrs.clear()
            avail_ios = extract_avail_ios(all_attrs)
            orig_mod = extract_orig_mod(all_attrs)

            delta = count_braces_delta(rest)
            cur_scope = scope_stack[-1] if scope_stack else None
            in_proto = (cur_scope is not None and cur_scope[1] == "proto")
            cur_type = cur_scope[2] if cur_scope is not None else None
            in_skip = (cur_scope is not None and cur_scope[1] == "skip")

            if in_skip:
                brace_depth += delta
                while scope_stack and brace_depth < scope_stack[-1][0]:
                    scope_stack.pop()
                continue

            hdr_no_brace = rest.split("{", 1)[0].split("(", 1)[0]
            is_public = in_proto or bool(re.search(r"\b(public|open)\b", hdr_no_brace))
            is_internal_only = bool(re.search(r"\b(private|fileprivate|internal|package)\b", hdr_no_brace))
            if is_internal_only and not re.search(r"\b(public|open)\b", hdr_no_brace):
                is_public = False

            # extension
            mext = RE_EXT_DECL.match(rest)
            if mext:
                tmod, tname = self.resolve_extension_target(mod, mext.group(1))
                trec = self.get_or_create_type(tmod, tname, TYPE_STRUCT, 0)
                after = rest[mext.end():].strip()
                if after.startswith(":"):
                    conf_part = re.split(r"\bwhere\b|\{", after[1:], maxsplit=1)[0]
                    for c in split_top_level(conf_part, ","):
                        trec.add_conformance(c)
                if delta > 0:
                    scope_stack.append((brace_depth + delta, "ext", trec, True))
                    brace_depth += delta
                continue

            # nominal type declaration
            hdr_prefix = hdr_no_brace.split(":", 1)[0].split("=", 1)[0]
            if not re.search(r"\b(func|init|var|let|subscript|case|deinit|macro)\b", hdr_prefix):
                mt = RE_TYPE_DECL.search(hdr_prefix)
                if mt:
                    vis, kw, raw_name = mt.group(1), mt.group(2), mt.group(3)
                    tname = strip_backticks(raw_name)
                    if vis not in ("public", "open") and not in_proto:
                        if delta > 0:
                            scope_stack.append((brace_depth + delta, "skip", None, False))
                            brace_depth += delta
                        continue

                    kind = TYPE_KIND_MAP[kw]
                    tflags = 0
                    if "@frozen" in all_attrs:
                        tflags |= TFLAG_FROZEN
                    if "@propertyWrapper" in all_attrs:
                        tflags |= TFLAG_PROPERTY_WRAPPER
                    if "MainActor" in all_attrs:
                        tflags |= TFLAG_MAIN_ACTOR
                    if "@objc" in all_attrs:
                        tflags |= TFLAG_OBJC
                    if re.search(r"\bfinal\b", hdr_prefix):
                        tflags |= TFLAG_FINAL
                    if vis == "open":
                        tflags |= TFLAG_OPEN
                    if orig_mod and orig_mod != mod:
                        tflags |= TFLAG_HAS_ORIG_MOD

                    after_pos = rest.find(raw_name) + len(raw_name)
                    after = rest[after_pos:].lstrip()
                    gparams = ""
                    if after.startswith("<"):
                        gp_inner, gp_end = extract_balanced(after, 0, "<", ">")
                        gparams = "<" + gp_inner + ">"
                        tflags |= TFLAG_GENERIC
                        after = after[gp_end:].lstrip()

                    if kw == "typealias" and cur_type is not None:
                        under = after.split("=", 1)[1].split("{", 1)[0].strip() if "=" in after else ""
                        cur_type.add_member(MemberRec(
                            mod=mod, name=tname, kind=MEM_TYPEALIAS,
                            sig=under, return_type=under, generic_params=gparams, avail_ios=avail_ios,
                        ))
                        brace_depth += delta
                        continue

                    if cur_type is not None and not in_proto:
                        full_name = cur_type.full_name + "." + tname
                        tmod = cur_type.mod
                    else:
                        full_name = tname
                        tmod = mod

                    trec = self.get_or_create_type(tmod, full_name, kind, tflags, orig_mod=orig_mod)
                    if gparams and not trec.generic_params:
                        trec.generic_params = gparams
                    if avail_ios and not trec.avail_ios:
                        trec.avail_ios = avail_ios

                    if kw == "typealias":
                        if "=" in after:
                            trec.underlying_type = after.split("=", 1)[1].split("{", 1)[0].strip()
                    else:
                        if after.startswith(":"):
                            conf_part = re.split(r"\bwhere\b|\{", after[1:], maxsplit=1)[0]
                            for c in split_top_level(conf_part, ","):
                                c = c.strip()
                                if "Sendable" in c and not c.startswith("~"):
                                    trec.flags |= TFLAG_SENDABLE
                                if c.startswith("~"):
                                    trec.flags |= TFLAG_NONCOPYABLE
                                trec.add_conformance(c)

                    if delta > 0:
                        sk = "proto" if kw == "protocol" else "type"
                        scope_stack.append((brace_depth + delta, sk, trec, True))
                        brace_depth += delta
                    continue

            if not is_public:
                if delta > 0:
                    in_accessor_body = True
                    accessor_depth = brace_depth
                    brace_depth += delta
                continue

            mflags = 0
            if re.search(r"\bstatic\b", hdr_prefix):
                mflags |= MFLAG_STATIC
            if re.search(r"\bclass\b", hdr_prefix) and not re.search(r"\bclass\s+[A-Z]", hdr_prefix):
                mflags |= MFLAG_CLASS_MEMBER | MFLAG_STATIC
            if re.search(r"\bmutating\b", hdr_prefix):
                mflags |= MFLAG_MUTATING
            if "@inlinable" in all_attrs or "@_alwaysEmitIntoClient" in all_attrs:
                mflags |= MFLAG_INLINABLE
            if "MainActor" in all_attrs:
                mflags |= MFLAG_MAIN_ACTOR
            if "@_disfavoredOverload" in all_attrs:
                mflags |= MFLAG_DISFAVORED

            # init
            if cur_type is not None and re.search(r"\binit([?!])?\s*(?:<|\()", rest):
                mi_d = RE_INIT_DECL.search(rest)
                if mi_d:
                    if mi_d.group(1) == "?":
                        mflags |= MFLAG_OPTIONAL_INIT
                    gp = mi_d.group(2) or ""
                    p_start = rest.find("(", mi_d.end() - 1)
                    if p_start != -1:
                        p_inner, p_end = extract_balanced(rest, p_start, "(", ")")
                        labels, ptypes, psig = parse_params(p_inner)
                        tail_sig = rest[p_end:].split("{", 1)[0].split("where", 1)[0]
                        if re.search(r"\basync\b", tail_sig):
                            mflags |= MFLAG_ASYNC
                        if re.search(r"\brethrows\b", tail_sig):
                            mflags |= MFLAG_RETHROWS
                        elif re.search(r"\bthrows\b", tail_sig):
                            mflags |= MFLAG_THROWING
                        cur_type.add_member(MemberRec(
                            mod=mod, name="init", kind=MEM_INIT, flags=mflags,
                            sig=format_sig(psig, "", mflags),
                            param_labels=labels, param_types=ptypes,
                            return_type=cur_type.full_name, generic_params=gp,
                            avail_ios=avail_ios,
                        ))
                    if delta > 0:
                        in_accessor_body = True
                        accessor_depth = brace_depth
                        brace_depth += delta
                    continue

            # func
            if re.search(r"\bfunc\s+", rest):
                mf = RE_FUNC_DECL.search(rest)
                if mf:
                    fname = strip_backticks(mf.group(1))
                    is_op = bool(re.search(r"\b(prefix|infix|postfix)\s+func\b", rest)) or (
                        bool(fname) and not fname[0].isalpha() and fname[0] != "_"
                    )
                    after = rest[mf.end():].lstrip()
                    gp = ""
                    if after.startswith("<"):
                        gp_inner, gp_end = extract_balanced(after, 0, "<", ">")
                        gp = "<" + gp_inner + ">"
                        after = after[gp_end:].lstrip()
                    labels, ptypes, psig, rtype = "", "", "()", "Void"
                    if after.startswith("("):
                        p_inner, p_end = extract_balanced(after, 0, "(", ")")
                        labels, ptypes, psig = parse_params(p_inner)
                        tail = after[p_end:].split("{", 1)[0].split(" where ", 1)[0]
                        if re.search(r"\basync\b", tail):
                            mflags |= MFLAG_ASYNC
                        if re.search(r"\brethrows\b", tail):
                            mflags |= MFLAG_RETHROWS
                        elif re.search(r"\bthrows\b", tail):
                            mflags |= MFLAG_THROWING
                        if "->" in tail:
                            rtype = compact_ws(tail.split("->", 1)[1])
                    sig = format_sig(psig, rtype, mflags)
                    if cur_type is not None:
                        cur_type.add_member(MemberRec(
                            mod=mod, name=fname,
                            kind=MEM_OPERATOR if is_op else MEM_FUNC,
                            flags=mflags, sig=sig,
                            param_labels=labels, param_types=ptypes,
                            return_type=rtype, generic_params=gp, avail_ios=avail_ios,
                        ))
                    else:
                        self.add_func(FuncRec(
                            mod=mod, name=fname, flags=mflags, sig=sig,
                            param_labels=labels, param_types=ptypes,
                            return_type=rtype, generic_params=gp, avail_ios=avail_ios,
                        ))
                    if delta > 0:
                        in_accessor_body = True
                        accessor_depth = brace_depth
                        brace_depth += delta
                    continue

            # subscript
            if cur_type is not None and re.search(r"\bsubscript\s*(?:<|\()", rest):
                ms = RE_SUBSCRIPT_DECL.search(rest)
                if ms:
                    gp = ms.group(1) or ""
                    p_start = rest.find("(", ms.end() - 1)
                    labels, ptypes, psig, rtype = "", "", "()", ""
                    if p_start != -1:
                        p_inner, p_end = extract_balanced(rest, p_start, "(", ")")
                        labels, ptypes, psig = parse_params(p_inner)
                        tail = rest[p_end:].split("{", 1)[0]
                        if "->" in tail:
                            rtype = compact_ws(tail.split("->", 1)[1])
                    if "{" in rest and re.search(r"\bset\b", rest.split("{", 1)[1]):
                        mflags |= MFLAG_HAS_SETTER
                    cur_type.add_member(MemberRec(
                        mod=mod, name="subscript", kind=MEM_SUBSCRIPT,
                        flags=mflags, sig=format_sig(psig, rtype, mflags),
                        param_labels=labels, param_types=ptypes,
                        return_type=rtype, generic_params=gp, avail_ios=avail_ios,
                    ))
                    if delta > 0:
                        in_accessor_body = True
                        accessor_depth = brace_depth
                        brace_depth += delta
                    continue

            # var / let
            if cur_type is not None:
                mv = RE_VAR_DECL.search(rest)
                if mv:
                    kw, vname, vrest = mv.group(1), strip_backticks(mv.group(2)), mv.group(3)
                    vtype = compact_ws(vrest.split("{", 1)[0].split("=", 1)[0])
                    acc_part = vrest.split("{", 1)[1] if "{" in vrest else ""
                    if "nonmutating set" in acc_part:
                        mflags |= MFLAG_NONMUTATING_SET | MFLAG_HAS_SETTER
                    elif re.search(r"\bset\b", acc_part):
                        mflags |= MFLAG_HAS_SETTER
                    cur_type.add_member(MemberRec(
                        mod=mod, name=vname,
                        kind=MEM_LET if kw == "let" else MEM_VAR,
                        flags=mflags, sig=vtype, return_type=vtype, avail_ios=avail_ios,
                    ))
                    if delta > 0:
                        in_accessor_body = True
                        accessor_depth = brace_depth
                        brace_depth += delta
                    continue

            # enum case
            if cur_type is not None and cur_type.kind == TYPE_ENUM:
                mc = RE_CASE_DECL.match(rest)
                if mc:
                    body = mc.group(1).strip()
                    for cpart in split_top_level(body, ","):
                        cpart = cpart.strip()
                        if not cpart:
                            continue
                        if "=" in cpart:
                            cpart = cpart.split("=", 1)[0].strip()
                        if "(" in cpart:
                            cname = strip_backticks(cpart.split("(", 1)[0].strip())
                            p_inner, _ = extract_balanced(cpart, cpart.find("("), "(", ")")
                            labels, ptypes, psig = parse_params(p_inner)
                            if not ptypes:
                                ptypes = compact_ws(p_inner)
                                psig = "(" + ptypes + ")"
                            cur_type.add_member(MemberRec(
                                mod=mod, name=cname, kind=MEM_CASE,
                                sig=psig, param_labels=labels, param_types=ptypes,
                                return_type=cur_type.full_name, avail_ios=avail_ios,
                            ))
                        else:
                            cname = strip_backticks(cpart)
                            cur_type.add_member(MemberRec(
                                mod=mod, name=cname, kind=MEM_CASE,
                                sig=cur_type.full_name, return_type=cur_type.full_name, avail_ios=avail_ios,
                            ))
                    brace_depth += delta
                    continue

            if delta > 0:
                in_accessor_body = True
                accessor_depth = brace_depth
            brace_depth += delta
            while scope_stack and brace_depth < scope_stack[-1][0]:
                scope_stack.pop()

        return discovered_reexports


def load_symmap_lookup(symmap_path: Path):
    if not symmap_path.is_file():
        return lambda _sym: None
    f = open(symmap_path, "rb")
    mm = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
    magic, ver, _ndylibs, _nsyms, ht_cap, dylibs_off, ht_off, strtab_off = struct.unpack_from("<4s7I", mm, 0)
    if magic != b"RSM2" or ver != 2:
        mm.close()
        f.close()
        return lambda _sym: None

    def get_str(off: int) -> str:
        s = strtab_off + off
        e = mm.find(b"\x00", s)
        return mm[s:e].decode("utf-8", "replace")

    mask = ht_cap - 1

    def lookup(sym: str) -> Optional[str]:
        b = sym.encode("utf-8")
        h = fnv1a_bytes(b)
        idx = h & mask
        h16 = (h >> 48) & 0xFFFF
        while True:
            off = ht_off + idx * 8
            str_off, dylib_idx, slot_h16 = struct.unpack_from("<IHH", mm, off)
            if str_off == EMPTY_SLOT:
                return None
            if slot_h16 == h16 and get_str(str_off) == sym:
                name_off = struct.unpack_from("<I", mm, dylibs_off + dylib_idx * 12)[0]
                return get_str(name_off)
            idx = (idx + 1) & mask

    lookup._handle = (mm, f)  # type: ignore[attr-defined]
    return lookup


@dataclass
class LayoutRec:
    mod: str
    name: str
    size: int
    align: int
    stride: int
    is_pod: int
    is_resilient: int
    flags: int
    import_mod: str = ""


def _candidate_objc_aliases(name: str) -> List[str]:
    """Generate common C/ObjC typedef or enum names for a Swift type name."""
    cands: List[str] = []
    if "." in name:
        parts = name.split(".")
        joined = "".join(parts)
        cands.append(joined)
        cands.append(joined + "s")
        if not joined.startswith("NS"):
            cands.append("NS" + joined)
        if len(parts) == 2:
            parent, child = parts
            if parent.startswith("NS"):
                cands.append("UI" + parent[2:] + child)
                cands.append("NS" + parent[2:].replace("Constraint", "") + child)
            if parent.endswith("Generator"):
                stem = parent[:-9]
                # Deduplicate overlapping word (e.g. UIImpactFeedback + FeedbackStyle -> UIImpactFeedbackStyle)
                cands.append(stem + child)
                for k in range(min(len(stem), len(child)), 2, -1):
                    if stem.endswith(child[:k]):
                        cands.append(stem + child[k:])
                        break
    else:
        if not name.startswith("NS"):
            cands.append("NS" + name)
        if not name.endswith("Ref"):
            cands.append(name + "Ref")
    return cands


def _find_in_mod_bfs(mapping, modules: Dict[str, "ModuleRec"], mod_name: str, tname: str):
    key = (mod_name, tname)
    if key in mapping:
        return mapping[key]
    seen: Set[str] = {mod_name}
    q: deque[str] = deque()
    mrec = modules.get(mod_name)
    if mrec:
        for rx in mrec.reexports:
            if rx not in seen:
                seen.add(rx)
                q.append(rx)
    while q:
        rm = q.popleft()
        if (rm, tname) in mapping:
            return mapping[(rm, tname)]
        rmrec = modules.get(rm)
        if rmrec:
            for rx in rmrec.reexports:
                if rx not in seen:
                    seen.add(rx)
                    q.append(rx)
    return None


def _resolve_layout_target(mapping, modules: Dict[str, "ModuleRec"],
                           mod_name: str, tname: str, import_mod: str = "",
                           allow_generic_base: bool = False):
    if "<" in tname:
        if not allow_generic_base:
            return None
        tname = tname.split("<", 1)[0]
    hit = _find_in_mod_bfs(mapping, modules, mod_name, tname)
    if hit is not None:
        return hit
    if import_mod and import_mod != mod_name and import_mod in modules:
        hit = _find_in_mod_bfs(mapping, modules, import_mod, tname)
        if hit is not None:
            return hit
    for alias in _candidate_objc_aliases(tname):
        hit = _find_in_mod_bfs(mapping, modules, mod_name, alias)
        if hit is not None:
            return hit
        if import_mod and import_mod != mod_name and import_mod in modules:
            hit = _find_in_mod_bfs(mapping, modules, import_mod, alias)
            if hit is not None:
                return hit
    return None


def _find_booted_sim_udid() -> Optional[str]:
    try:
        out = subprocess.check_output(
            ["xcrun", "simctl", "list", "devices", "booted"],
            text=True, stderr=subprocess.DEVNULL, timeout=10,
        )
    except Exception:
        return None
    for line in out.splitlines():
        if "(Booted)" in line:
            m = re.search(r"\(([0-9A-Fa-f-]{36})\)", line)
            if m:
                return m.group(1)
    return None


def _build_probe_source(entries: List[Tuple[str, str, str, str]]) -> Tuple[str, Dict[int, int]]:
    imports: List[str] = []
    for _, _, _, imp in entries:
        if imp != "Swift" and imp not in imports:
            imports.append(imp)

    lines = [f"import {imp}" for imp in imports]
    lines.append("")
    lines.append("func emit<T>(_ mod: String, _ name: String, _ t: T.Type) {")
    lines.append('    print("\\(mod)\\t\\(name)\\t\\(MemoryLayout<T>.size)\\t\\(MemoryLayout<T>.alignment)\\t\\(MemoryLayout<T>.stride)\\t\\(_isPOD(t) ? 1 : 0)\\t\\(MemoryLayout<T?>.size == MemoryLayout<T>.size ? 1 : 0)\\t\\((t is AnyClass) ? 1 : 0)")')
    lines.append("}")
    lines.append("")
    line_to_entry: Dict[int, int] = {}
    for idx, (mod, disp, expr, _) in enumerate(entries):
        line_no = len(lines) + 1
        line_to_entry[line_no] = idx
        lines.append(f'emit("{mod}", "{disp}", {expr}.self)')
    return "\n".join(lines) + "\n", line_to_entry


def probe_layouts(sdk_path: Path, builder: "SdkFullBuilder") -> Tuple[List[LayoutRec], str]:
    """Run a batched swiftc probe to measure exact MemoryLayout<T> metrics.

    Prefers iOS Simulator (xcrun simctl spawn on an already-booted simulator).
    Automatically filters out unavailable/warning/deprecated/zero-sized types so
    the final batched probe compiles with 0 errors and 0 warnings.
    Falls back to arm64 macOS for non-UIKit types if simctl execution is unavailable.
    """
    sim_udid = _find_booted_sim_udid()
    use_sim = sim_udid is not None

    with tempfile.TemporaryDirectory(prefix="rswk2_layout_") as td:
        tmp = Path(td)
        swift_src = tmp / "probe.swift"
        probe_bin = tmp / "probe"

        active_entries: List[Tuple[str, str, str, str]] = (
            list(LAYOUT_PROBE_TYPES) if use_sim else [
                e for e in LAYOUT_PROBE_TYPES if e[3] != "UIKit"
            ]
        )
        # Deduplicate by (mod, disp)
        seen_keys: Set[Tuple[str, str]] = set()
        dedup_entries: List[Tuple[str, str, str, str]] = []
        for e in active_entries:
            k = (e[0], e[1])
            if k not in seen_keys:
                seen_keys.add(k)
                dedup_entries.append(e)
        active_entries = dedup_entries
        import_map: Dict[Tuple[str, str], str] = {(e[0], e[1]): e[3] for e in active_entries}

        if use_sim:
            mode = f"iOS Simulator arm64 ({sim_udid})"
            base_cmd = [
                "xcrun", "--sdk", "iphonesimulator", "swiftc", "-O",
                "-warnings-as-errors",
                "-sdk", str(sdk_path),
                "-target", "arm64-apple-ios17.0-simulator",
            ]
        else:
            mode = "arm64 macOS fallback (no booted iOS Simulator; UIKit skipped)"
            mac_sdk = subprocess.check_output(
                ["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True
            ).strip()
            base_cmd = [
                "xcrun", "--sdk", "macosx", "swiftc", "-O",
                "-warnings-as-errors",
                "-sdk", mac_sdk,
                "-target", "arm64-apple-macosx14.0",
            ]

        skipped: List[str] = []
        diag_re = re.compile(r"probe\.swift:(\d+):\d+:\s*(?:error|warning):")
        for attempt in range(5):
            src_text, line_to_entry = _build_probe_source(active_entries)
            swift_src.write_text(src_text)
            res = subprocess.run(
                base_cmd + [str(swift_src), "-o", str(probe_bin)],
                text=True, capture_output=True, timeout=180,
            )
            if res.returncode == 0:
                break
            bad_idxs: Set[int] = set()
            for dline in (res.stderr + "\n" + res.stdout).splitlines():
                md = diag_re.search(dline)
                if md:
                    ln = int(md.group(1))
                    if ln in line_to_entry:
                        bad_idxs.add(line_to_entry[ln])
            if not bad_idxs:
                raise RuntimeError(
                    f"probe compilation failed without identifiable probe lines (attempt {attempt + 1}):\n{res.stderr}"
                )
            for bi in sorted(bad_idxs):
                skipped.append(f"{active_entries[bi][0]}.{active_entries[bi][1]}")
            active_entries = [e for i, e in enumerate(active_entries) if i not in bad_idxs]
        else:
            raise RuntimeError("probe compilation exceeded max filter retries")

        if skipped:
            print(f"  Layout probe skipped {len(skipped)} unavailable/warning type(s): {', '.join(skipped)}")

        if use_sim:
            out = subprocess.check_output(
                ["xcrun", "simctl", "spawn", sim_udid, str(probe_bin)],
                text=True, timeout=30,
            )
        else:
            out = subprocess.check_output([str(probe_bin)], text=True, timeout=30)

    recs: List[LayoutRec] = []
    zero_sized: List[str] = []
    for raw in out.splitlines():
        parts = raw.strip().split("\t")
        if len(parts) != 8:
            continue
        mod, name = parts[0], parts[1]
        size, align, stride = int(parts[2]), int(parts[3]), int(parts[4])
        is_pod = int(parts[5])
        opt_same = int(parts[6])
        is_ref = int(parts[7])
        if size == 0 or align == 0 or stride < size:
            zero_sized.append(f"{mod}.{name}")
            continue

        imp_mod = import_map.get((mod, name), mod)
        # Determine resilience empirically from parsed .swiftinterface / C headers.
        trec = _resolve_layout_target(
            builder.types, builder.modules, mod, name, imp_mod, allow_generic_base=True
        )
        if is_ref:
            is_resilient = 0
        elif trec is not None:
            if trec.kind == TYPE_CLASS or (trec.flags & TFLAG_FROM_C_HEADER) or (trec.flags & TFLAG_FROZEN):
                is_resilient = 0
            elif trec.kind == TYPE_TYPEALIAS:
                is_resilient = 0
            else:
                is_resilient = 1
        else:
            is_resilient = 1

        flags = 0
        if is_pod:
            flags |= LFLAG_POD
        if is_resilient:
            flags |= LFLAG_RESILIENT
        if is_ref:
            flags |= LFLAG_REFERENCE
        if opt_same:
            flags |= LFLAG_EXTRA_INHAB

        recs.append(LayoutRec(
            mod=mod, name=name, size=size, align=align, stride=stride,
            is_pod=is_pod, is_resilient=is_resilient, flags=flags,
            import_mod=imp_mod,
        ))

    if zero_sized:
        print(f"  Layout probe omitted {len(zero_sized)} zero-sized type(s): {', '.join(zero_sized)}")
    return recs, mode


def write_rswk2(builder: SdkFullBuilder, out_path: Path, symmap_path: Path,
                layouts: Optional[List[LayoutRec]] = None) -> dict:
    st = StrTab()

    mod_names = sorted(builder.modules.keys())
    mod_idx_map = {name: i for i, name in enumerate(mod_names)}

    types_list = sorted(builder.types.values(), key=lambda t: (mod_idx_map[t.mod], t.full_name))
    type_idx_map = {(t.mod, t.full_name): i for i, t in enumerate(types_list)}

    funcs_list = sorted(builder.funcs, key=lambda f: (mod_idx_map[f.mod], f.name))

    objc_list = sorted(builder.objc_classes.values(), key=lambda c: (mod_idx_map[c.mod], c.name))
    objc_idx_map = {c.name: i for i, c in enumerate(objc_list)}

    # Group ranges per module
    mod_type_ranges: Dict[int, List[int]] = defaultdict(list)
    for ti, t in enumerate(types_list):
        mod_type_ranges[mod_idx_map[t.mod]].append(ti)

    mod_func_ranges: Dict[int, List[int]] = defaultdict(list)
    for fi, fn in enumerate(funcs_list):
        mod_func_ranges[mod_idx_map[fn.mod]].append(fi)

    mod_objc_ranges: Dict[int, List[int]] = defaultdict(list)
    for oi, oc in enumerate(objc_list):
        mod_objc_ranges[mod_idx_map[oc.mod]].append(oi)

    # Modules + re-exports
    reexports_arr: List[int] = []
    modules_bin = bytearray()
    for mi, mname in enumerate(mod_names):
        mrec = builder.modules[mname]
        rx_start = len(reexports_arr)
        for rx in mrec.reexports:
            if rx in mod_idx_map:
                reexports_arr.append(mod_idx_map[rx])
        rx_count = len(reexports_arr) - rx_start
        t_idxs = mod_type_ranges.get(mi, [])
        f_idxs = mod_func_ranges.get(mi, [])
        o_idxs = mod_objc_ranges.get(mi, [])
        modules_bin.extend(struct.pack(
            "<10I",
            st.intern(mname),
            rx_start, rx_count,
            t_idxs[0] if t_idxs else 0, len(t_idxs),
            f_idxs[0] if f_idxs else 0, len(f_idxs),
            o_idxs[0] if o_idxs else 0, len(o_idxs),
            0,
        ))
    reexports_bin = struct.pack(f"<{len(reexports_arr)}I", *reexports_arr) if reexports_arr else b""

    # Types + Members (contiguous by (type_idx, name))
    types_bin = bytearray()
    members_bin = bytearray()
    member_ht_entries: List[Tuple[int, str, int, int]] = []
    total_members = 0

    for ti, t in enumerate(types_list):
        sorted_mems = sorted(t.members, key=lambda m: m.name)
        m_start = total_members
        m_count = len(sorted_mems)
        i = 0
        while i < m_count:
            j = i + 1
            while j < m_count and sorted_mems[j].name == sorted_mems[i].name:
                j += 1
            member_ht_entries.append((ti, sorted_mems[i].name, m_start + i, j - i))
            i = j

        for m in sorted_mems:
            m_mod_idx = mod_idx_map.get(m.mod, mod_idx_map[t.mod])
            members_bin.extend(struct.pack(
                "<11I",
                ti,
                m_mod_idx,
                st.intern(m.name),
                m.kind,
                m.flags,
                st.intern(m.sig),
                st.intern(m.param_labels),
                st.intern(m.param_types),
                st.intern(m.return_type),
                st.intern(m.generic_params),
                st.intern(m.avail_ios),
            ))
        total_members += m_count

        parent_idx = EMPTY_SLOT
        if "." in t.full_name:
            parent_full = t.full_name.rsplit(".", 1)[0]
            parent_idx = type_idx_map.get((t.mod, parent_full), EMPTY_SLOT)

        oc_idx = objc_idx_map.get(t.full_name, EMPTY_SLOT)
        if t.full_name in builder.tbd_objc_classes:
            t.flags |= TFLAG_TBD_VERIFIED

        orig_mod_off = st.intern(t.orig_mod) if (t.orig_mod and t.orig_mod != t.mod) else 0
        if orig_mod_off:
            t.flags |= TFLAG_HAS_ORIG_MOD

        types_bin.extend(struct.pack(
            "<14I",
            mod_idx_map[t.mod],
            orig_mod_off,
            parent_idx,
            st.intern(t.name),
            st.intern(t.full_name),
            t.kind,
            t.flags,
            st.intern(t.generic_params),
            st.intern(",".join(t.conformances)),
            st.intern(t.underlying_type),
            st.intern(t.avail_ios),
            m_start,
            m_count,
            oc_idx,
        ))

    # Free functions
    funcs_bin = bytearray()
    func_ht_entries: List[Tuple[int, str, int, int]] = []
    i = 0
    nf = len(funcs_list)
    while i < nf:
        j = i + 1
        while j < nf and funcs_list[j].mod == funcs_list[i].mod and funcs_list[j].name == funcs_list[i].name:
            j += 1
        func_ht_entries.append((mod_idx_map[funcs_list[i].mod], funcs_list[i].name, i, j - i))
        i = j

    for fn in funcs_list:
        funcs_bin.extend(struct.pack(
            "<11I",
            mod_idx_map[fn.mod],
            st.intern(fn.name),
            fn.flags,
            st.intern(fn.sig),
            st.intern(fn.param_labels),
            st.intern(fn.param_types),
            st.intern(fn.return_type),
            st.intern(fn.generic_params),
            st.intern(fn.avail_ios),
            st.intern(fn.mangled_sym),
            fn.verified,
        ))

    # ObjC classes, properties, and selectors
    objc_classes_bin = bytearray()
    objc_props_bin = bytearray()
    objc_sels_bin = bytearray()
    objc_prop_ht_entries: List[Tuple[int, str, int]] = []
    objc_csel_ht_entries: List[Tuple[int, str, int]] = []
    sel_names_index: List[Tuple[str, int]] = []
    total_props = 0
    total_sels = 0
    tbd_verified_objc = 0

    for ci, oc in enumerate(objc_list):
        if oc.name in builder.tbd_objc_classes:
            oc.flags |= OFLAG_TBD_VERIFIED
            tbd_verified_objc += 1

        super_idx = objc_idx_map.get(oc.super_name, EMPTY_SLOT) if oc.super_name else EMPTY_SLOT

        sorted_props = sorted(oc.props.values(), key=lambda p: p.name)
        p_start = total_props
        p_count = len(sorted_props)
        for pi_rel, pr in enumerate(sorted_props):
            objc_prop_ht_entries.append((ci, pr.name, p_start + pi_rel))
            objc_props_bin.extend(struct.pack(
                "<6I",
                ci,
                st.intern(pr.name),
                st.intern(pr.prop_type),
                st.intern(pr.getter),
                st.intern(pr.setter),
                pr.flags,
            ))
        total_props += p_count

        sorted_sels = sorted(oc.sels.values(), key=lambda s: s.name)
        s_start = total_sels
        s_count = len(sorted_sels)
        for si_rel, sr in enumerate(sorted_sels):
            sidx = s_start + si_rel
            objc_csel_ht_entries.append((ci, sr.name, sidx))
            sel_names_index.append((sr.name, sidx))
            objc_sels_bin.extend(struct.pack(
                "<5I",
                ci,
                st.intern(sr.name),
                st.intern(sr.ret_type),
                st.intern(sr.sig),
                sr.flags,
            ))
        total_sels += s_count

        objc_classes_bin.extend(struct.pack(
            "<10I",
            mod_idx_map[oc.mod],
            st.intern(oc.name),
            st.intern(oc.super_name),
            super_idx,
            st.intern(",".join(oc.protocols)),
            oc.flags,
            p_start, p_count,
            s_start, s_count,
        ))

    # Build selector-by-name indirection array & objc_sel_ht
    sel_names_index.sort(key=lambda x: x[0])
    objc_sel_by_name_bin = (
        struct.pack(f"<{len(sel_names_index)}I", *(x[1] for x in sel_names_index))
        if sel_names_index else b""
    )
    objc_sel_ht_entries: List[Tuple[str, int, int]] = []
    i = 0
    ns = len(sel_names_index)
    while i < ns:
        j = i + 1
        while j < ns and sel_names_index[j][0] == sel_names_index[i][0]:
            j += 1
        objc_sel_ht_entries.append((sel_names_index[i][0], i, j - i))
        i = j

    # ABI table (cross-check against SDK .tbd exports AND symmap if available)
    sym_lookup = load_symmap_lookup(symmap_path)
    abi_bin = bytearray()
    abi_verified = 0
    abi_keys: List[str] = []
    for key, sym, kind in CURATED_ABI_ENTRIES:
        dylib = sym_lookup(sym)
        if dylib is None:
            dylib = builder.tbd_sym_to_dylib.get(sym)
        verified = 1 if dylib is not None else 0
        if verified:
            abi_verified += 1
        abi_keys.append(key)
        abi_bin.extend(struct.pack(
            "<5I",
            st.intern(key),
            st.intern(sym),
            st.intern(dylib or ""),
            kind,
            verified,
        ))

    # Build open-addressing hash tables
    def build_ht1(items: List[Tuple[int, int]]) -> Tuple[int, bytes]:
        cap = next_pow2(len(items))
        table = [(EMPTY_SLOT, 0)] * cap
        mask = cap - 1
        for h, val in items:
            idx = h & mask
            while table[idx][0] != EMPTY_SLOT:
                idx = (idx + 1) & mask
            table[idx] = (val, (h >> 32) & 0xFFFFFFFF)
        return cap, b"".join(struct.pack("<2I", a, b) for a, b in table)

    def build_htn(items: List[Tuple[int, int, int]]) -> Tuple[int, bytes]:
        cap = next_pow2(len(items))
        table = [(EMPTY_SLOT, 0, 0)] * cap
        mask = cap - 1
        for h, start, count in items:
            idx = h & mask
            while table[idx][0] != EMPTY_SLOT:
                idx = (idx + 1) & mask
            table[idx] = (start, count, (h >> 32) & 0xFFFFFFFF)
        return cap, b"".join(struct.pack("<3I", a, b, c) for a, b, c in table)

    mod_ht_cap, mod_ht_bin = build_ht1([(hash_str(m), i) for i, m in enumerate(mod_names)])
    type_ht_cap, type_ht_bin = build_ht1([(hash_idx_name(mod_idx_map[t.mod], t.full_name), ti) for ti, t in enumerate(types_list)])
    member_ht_cap, member_ht_bin = build_htn([(hash_idx_name(ti, name), s, c) for ti, name, s, c in member_ht_entries])
    func_ht_cap, func_ht_bin = build_htn([(hash_idx_name(mi, name), s, c) for mi, name, s, c in func_ht_entries])
    objc_class_ht_cap, objc_class_ht_bin = build_ht1([(hash_str(oc.name), ci) for ci, oc in enumerate(objc_list)])
    objc_prop_ht_cap, objc_prop_ht_bin = build_ht1([(hash_idx_name(ci, pname), pidx) for ci, pname, pidx in objc_prop_ht_entries])
    objc_sel_ht_cap, objc_sel_ht_bin = build_htn([(hash_str(sname), s, c) for sname, s, c in objc_sel_ht_entries])
    objc_csel_ht_cap, objc_csel_ht_bin = build_ht1([(hash_idx_name(ci, sname), sidx) for ci, sname, sidx in objc_csel_ht_entries])
    abi_ht_cap, abi_ht_bin = build_ht1([(hash_str(k), i) for i, k in enumerate(abi_keys)])

    sdk_ver_off = st.intern(builder.sdk_ver)
    swift_ver_off = st.intern(builder.swift_ver)
    target_off = st.intern("arm64-apple-ios-simulator")

    # Build optional empirical layout section (pointed to by hdr->reserved1).
    layout_recs = layouts or []
    layout_name_offs: List[int] = [st.intern(ly.name) for ly in layout_recs]
    strtab_bytes = bytes(st.buf)

    # 8-byte aligned section layout (header = 192 bytes)
    off = 192
    modules_off = off; off = align_up(off + len(modules_bin))
    reexports_off = off; off = align_up(off + len(reexports_bin))
    types_off = off; off = align_up(off + len(types_bin))
    members_off = off; off = align_up(off + len(members_bin))
    funcs_off = off; off = align_up(off + len(funcs_bin))
    objc_classes_off = off; off = align_up(off + len(objc_classes_bin))
    objc_props_off = off; off = align_up(off + len(objc_props_bin))
    objc_sels_off = off; off = align_up(off + len(objc_sels_bin))
    objc_sel_by_name_off = off; off = align_up(off + len(objc_sel_by_name_bin))
    abi_off = off; off = align_up(off + len(abi_bin))

    mod_ht_off = off; off = align_up(off + len(mod_ht_bin))
    type_ht_off = off; off = align_up(off + len(type_ht_bin))
    member_ht_off = off; off = align_up(off + len(member_ht_bin))
    func_ht_off = off; off = align_up(off + len(func_ht_bin))
    objc_class_ht_off = off; off = align_up(off + len(objc_class_ht_bin))
    objc_prop_ht_off = off; off = align_up(off + len(objc_prop_ht_bin))
    objc_sel_ht_off = off; off = align_up(off + len(objc_sel_ht_bin))
    objc_csel_ht_off = off; off = align_up(off + len(objc_csel_ht_bin))
    abi_ht_off = off; off = align_up(off + len(abi_ht_bin))
    strtab_off = off; off = align_up(off + len(strtab_bytes))

    layout_section_off = 0
    layouts_off = 0
    layout_ht_off = 0
    layout_type_ht_off = 0
    layout_hdr_bin = b""
    layouts_bin = bytearray()
    layout_ht_bin = b""
    layout_type_ht_bin = b""
    layout_linked = 0

    if layout_recs:
        layout_ht_items: List[Tuple[int, int]] = []
        layout_type_ht_items: List[Tuple[int, int]] = []
        seen_type_idxs: Set[int] = set()
        for li, ly in enumerate(layout_recs):
            mi = mod_idx_map.get(ly.mod, EMPTY_SLOT)
            if mi == EMPTY_SLOT:
                continue
            resolved_ti = _resolve_layout_target(
                type_idx_map, builder.modules, ly.mod, ly.name, ly.import_mod
            )
            ti = resolved_ti if resolved_ti is not None else EMPTY_SLOT
            if ti != EMPTY_SLOT:
                layout_linked += 1
            cur_li = len(layouts_bin) // 40
            layouts_bin.extend(struct.pack(
                "<10I",
                mi,
                ti,
                layout_name_offs[li],
                ly.size,
                ly.align,
                ly.stride,
                ly.is_pod,
                ly.is_resilient,
                ly.flags,
                0,  # reserved
            ))
            layout_ht_items.append((hash_idx_name(mi, ly.name), cur_li))
            if ti != EMPTY_SLOT and ti not in seen_type_idxs:
                seen_type_idxs.add(ti)
                ht = fnv1a_bytes(struct.pack("<I", ti))
                layout_type_ht_items.append((ht, cur_li))

        nlayouts = len(layouts_bin) // 40
        layout_ht_cap, layout_ht_bin = build_ht1(layout_ht_items)
        layout_type_ht_cap, layout_type_ht_bin = build_ht1(layout_type_ht_items)

        layout_section_off = off; off = align_up(off + 32)
        layouts_off = off; off = align_up(off + len(layouts_bin))
        layout_ht_off = off; off = align_up(off + len(layout_ht_bin))
        layout_type_ht_off = off; off = align_up(off + len(layout_type_ht_bin))
        layout_hdr_bin = struct.pack(
            "<4s7I",
            LAYOUT_MAGIC,
            LAYOUT_VERSION,
            nlayouts,
            layout_ht_cap,
            layout_type_ht_cap,
            layouts_off,
            layout_ht_off,
            layout_type_ht_off,
        )

    hdr = struct.pack(
        "<5s3x46I",
        b"RSWK2",
        2,  # version
        0,  # flags
        sdk_ver_off,
        swift_ver_off,
        target_off,
        len(mod_names),
        len(reexports_arr),
        len(types_list),
        total_members,
        len(funcs_list),
        len(objc_list),
        total_props,
        total_sels,
        len(CURATED_ABI_ENTRIES),
        0,  # reserved0
        mod_ht_cap,
        type_ht_cap,
        member_ht_cap,
        func_ht_cap,
        objc_class_ht_cap,
        objc_prop_ht_cap,
        objc_sel_ht_cap,
        objc_csel_ht_cap,
        abi_ht_cap,
        modules_off,
        reexports_off,
        types_off,
        members_off,
        funcs_off,
        objc_classes_off,
        objc_props_off,
        objc_sels_off,
        objc_sel_by_name_off,
        abi_off,
        mod_ht_off,
        type_ht_off,
        member_ht_off,
        func_ht_off,
        objc_class_ht_off,
        objc_prop_ht_off,
        objc_sel_ht_off,
        objc_csel_ht_off,
        abi_ht_off,
        strtab_off,
        len(strtab_bytes),
        layout_section_off,  # reserved1 -> optional RLYT layout section offset
    )
    assert len(hdr) == 192, f"unexpected header size {len(hdr)}"

    out = bytearray(hdr)

    def append_at(target_off: int, data: bytes) -> None:
        if len(out) < target_off:
            out.extend(b"\x00" * (target_off - len(out)))
        out.extend(data)

    append_at(modules_off, bytes(modules_bin))
    append_at(reexports_off, reexports_bin)
    append_at(types_off, bytes(types_bin))
    append_at(members_off, bytes(members_bin))
    append_at(funcs_off, bytes(funcs_bin))
    append_at(objc_classes_off, bytes(objc_classes_bin))
    append_at(objc_props_off, bytes(objc_props_bin))
    append_at(objc_sels_off, bytes(objc_sels_bin))
    append_at(objc_sel_by_name_off, objc_sel_by_name_bin)
    append_at(abi_off, bytes(abi_bin))
    append_at(mod_ht_off, mod_ht_bin)
    append_at(type_ht_off, type_ht_bin)
    append_at(member_ht_off, member_ht_bin)
    append_at(func_ht_off, func_ht_bin)
    append_at(objc_class_ht_off, objc_class_ht_bin)
    append_at(objc_prop_ht_off, objc_prop_ht_bin)
    append_at(objc_sel_ht_off, objc_sel_ht_bin)
    append_at(objc_csel_ht_off, objc_csel_ht_bin)
    append_at(abi_ht_off, abi_ht_bin)
    append_at(strtab_off, strtab_bytes)
    if layout_section_off:
        append_at(layout_section_off, layout_hdr_bin)
        append_at(layouts_off, bytes(layouts_bin))
        append_at(layout_ht_off, layout_ht_bin)
        append_at(layout_type_ht_off, layout_type_ht_bin)

    out_path.write_bytes(out)
    return {
        "modules": len(mod_names),
        "module_names": mod_names,
        "reexports": len(reexports_arr),
        "types": len(types_list),
        "members": total_members,
        "funcs": len(funcs_list),
        "objc_classes": len(objc_list),
        "objc_classes_tbd_verified": tbd_verified_objc,
        "objc_props": total_props,
        "objc_sels": total_sels,
        "objc_unique_sels": len(objc_sel_ht_entries),
        "abi_total": len(CURATED_ABI_ENTRIES),
        "abi_verified": abi_verified,
        "tbd_syms": len(builder.tbd_syms),
        "layouts": len(layouts_bin) // 40,
        "layouts_linked": layout_linked,
        "bytes": len(out),
        "strtab_bytes": len(strtab_bytes),
    }


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("-o", "--out", type=Path, default=DEFAULT_OUT)
    ap.add_argument("--symmap", type=Path, default=DEFAULT_SYMMAP)
    ap.add_argument("--sdk-path", type=Path, default=None)
    ap.add_argument("--no-layout-probe", action="store_true",
                    help="Skip empirical MemoryLayout<T> swiftc probe")
    args = ap.parse_args()

    t0 = time.perf_counter()
    if args.sdk_path:
        sdk_path = args.sdk_path
    else:
        sdk_path = Path(subprocess.check_output(
            ["xcrun", "--sdk", "iphonesimulator", "--show-sdk-path"], text=True
        ).strip())
    sdk_ver = subprocess.check_output(
        ["xcrun", "--sdk", "iphonesimulator", "--show-sdk-version"], text=True
    ).strip()
    swift_ver_raw = subprocess.check_output(
        ["swiftc", "--version"], text=True, stderr=subprocess.DEVNULL
    )
    msw = re.search(r"Apple Swift version ([0-9.]+)", swift_ver_raw)
    swift_ver = msw.group(1) if msw else "unknown"

    builder = SdkFullBuilder(sdk_path, sdk_ver, swift_ver)

    # Queue modules; dynamically enqueue discovered @_exported & backing '_' header modules.
    queue: deque[str] = deque(TARGET_MODULES)
    seen: Set[str] = set()
    si_mods: List[Tuple[str, Path]] = []

    # Pass 1: parse headers (so ObjC/C base types exist before Swift extensions reference them) & collect .swiftinterfaces & .tbds.
    while queue:
        mod = queue.popleft()
        if mod in seen:
            continue
        seen.add(mod)

        si = builder.find_swiftinterface(mod)
        hdr = builder.find_headers_dir(mod)
        tbd = builder.find_tbd(mod)
        if si is None and hdr is None and tbd is None:
            continue

        builder.ensure_module(mod)
        if hdr is not None:
            backing = builder.parse_headers_for_module(mod)
            for b in backing:
                if b not in seen:
                    queue.append(b)
        if tbd is not None:
            builder.parse_tbd_for_module(mod)
        if si is not None:
            si_mods.append((mod, si))

    # Pass 2: parse Swift .swiftinterface files in dependency order (Swift first, then re-exports).
    # Keep parsing any newly discovered @_exported modules that exist in the SDK.
    si_queue: deque[Tuple[str, Path]] = deque(si_mods)
    queued_si: Set[str] = {m for m, _ in si_mods}
    while si_queue:
        mod, si_path = si_queue.popleft()
        reexports = builder.parse_swiftinterface(mod, si_path)
        for rx in reexports:
            if rx not in queued_si:
                rx_si = builder.find_swiftinterface(rx)
                rx_hdr = builder.find_headers_dir(rx)
                if rx_hdr is not None and rx not in builder.parsed_headers_mods:
                    builder.parse_headers_for_module(rx)
                if rx_si is not None:
                    queued_si.add(rx)
                    si_queue.append((rx, rx_si))
                if builder.find_tbd(rx) is not None:
                    builder.parse_tbd_for_module(rx)

    t1 = time.perf_counter()
    layouts: List[LayoutRec] = []
    probe_mode = "disabled"
    if not args.no_layout_probe:
        layouts, probe_mode = probe_layouts(sdk_path, builder)
    t_probe = time.perf_counter()
    stats = write_rswk2(builder, args.out, args.symmap, layouts=layouts)
    t2 = time.perf_counter()

    print(f"Built {args.out}")
    print(f"  SDK:          iPhoneSimulator {sdk_ver} (Swift {swift_ver}, arm64-apple-ios-simulator)")
    print(f"  Modules:      {stats['modules']} (reexports: {stats['reexports']})")
    print(f"  Module list:  {', '.join(stats['module_names'])}")
    print(f"  Types:        {stats['types']:,}")
    print(f"  Members:      {stats['members']:,}")
    print(f"  Free funcs:   {stats['funcs']:,}")
    print(f"  ObjC classes: {stats['objc_classes']:,} ({stats['objc_classes_tbd_verified']:,} TBD-verified)")
    print(f"  ObjC props:   {stats['objc_props']:,}")
    print(f"  ObjC sels:    {stats['objc_sels']:,} ({stats['objc_unique_sels']:,} unique)")
    print(f"  ABI entries:  {stats['abi_verified']}/{stats['abi_total']} verified (TBD syms scanned: {stats['tbd_syms']:,})")
    print(f"  Layouts:      {stats['layouts']} ({stats['layouts_linked']} linked to types[]) [{probe_mode}]")
    print(f"  Size:         {stats['bytes']:,} bytes ({stats['bytes'] / (1024 * 1024):.2f} MiB), strtab {stats['strtab_bytes']:,} B")
    print(f"  Time:         parse {(t1 - t0) * 1000.0:.1f} ms, probe {(t_probe - t1) * 1000.0:.1f} ms, emit {(t2 - t_probe) * 1000.0:.1f} ms, total {(t2 - t0) * 1000.0:.1f} ms")


if __name__ == "__main__":
    main()
