// Modules that the programs import, beside those of tests/one/prelude.swift. Declarations only.
// module: Observation
import Swift
public protocol Observable {}
@attached(member, names: named(_$observationRegistrar), named(access), named(withMutation), named(shouldNotifyObservers))
@attached(memberAttribute)
@attached(extension, conformances: Observable)
public macro Observable() = #externalMacro(module: "ObservationMacros", type: "ObservableMacro")
@attached(accessor, names: named(init), named(get), named(set), named(_modify))
@attached(peer, names: prefixed(_))
public macro ObservationTracked() = #externalMacro(module: "ObservationMacros", type: "ObservationTrackedMacro")
@attached(accessor, names: named(willSet))
public macro ObservationIgnored() = #externalMacro(module: "ObservationMacros", type: "ObservationIgnoredMacro")
public struct ObservationRegistrar: Sendable {
  public init()
}
// module: Testing
import Swift
@_exported import Foundation
public struct Comment: Sendable, ExpressibleByStringLiteral { public init(stringLiteral: String) }
public struct SourceLocation: Sendable { public var line: Int { get } }
@freestanding(expression) public macro _sourceLocation() -> SourceLocation = #externalMacro(module: "TestingMacros", type: "SourceLocationMacro")
@freestanding(expression) public macro expect(_ condition: Bool, _ comment: @autoclosure () -> Comment? = nil, sourceLocation: SourceLocation = #_sourceLocation) = #externalMacro(module: "TestingMacros", type: "ExpectMacro")
@freestanding(expression) public macro expect<E, R>(throws errorType: E.Type, _ comment: @autoclosure () -> Comment? = nil, sourceLocation: SourceLocation = #_sourceLocation, performing expression: () throws -> R) -> E? = #externalMacro(module: "TestingMacros", type: "ExpectThrowsMacro") where E: Error
@freestanding(expression) public macro expect<R>(_ comment: @autoclosure () -> Comment? = nil, sourceLocation: SourceLocation = #_sourceLocation, performing expression: () throws -> R, throws errorMatcher: (any Error) throws -> Bool) -> (any Error)? = #externalMacro(module: "TestingMacros", type: "ExpectThrowsMacro")
@freestanding(expression) public macro expect(processExitsWith expectedExitCondition: Int, _ comment: @autoclosure () -> Comment? = nil, sourceLocation: SourceLocation = #_sourceLocation, performing expression: @escaping @Sendable () async throws -> Void) -> Int? = #externalMacro(module: "TestingMacros", type: "ExitTestExpectMacro")
@freestanding(expression) public macro expect<E, R>(throws error: E, _ comment: @autoclosure () -> Comment? = nil, sourceLocation: SourceLocation = #_sourceLocation, performing expression: () throws -> R) -> E? = #externalMacro(module: "TestingMacros", type: "ExpectThrowsMacro") where E: Equatable, E: Error
@freestanding(expression) public macro require<E, R>(throws errorType: E.Type, _ comment: @autoclosure () -> Comment? = nil, sourceLocation: SourceLocation = #_sourceLocation, performing expression: () throws -> R) -> E = #externalMacro(module: "TestingMacros", type: "RequireThrowsMacro") where E: Error
@freestanding(expression) public macro require<R>(throws _: Never.Type, _ comment: @autoclosure () -> Comment? = nil, sourceLocation: SourceLocation = #_sourceLocation, performing expression: () throws -> R) = #externalMacro(module: "TestingMacros", type: "RequireThrowsNeverMacro")
@freestanding(expression) public macro require<E, R>(throws error: E, _ comment: @autoclosure () -> Comment? = nil, sourceLocation: SourceLocation = #_sourceLocation, performing expression: () throws -> R) -> E = #externalMacro(module: "TestingMacros", type: "RequireThrowsMacro") where E: Equatable, E: Error
@freestanding(expression) public macro require<R>(_ comment: @autoclosure () -> Comment? = nil, sourceLocation: SourceLocation = #_sourceLocation, performing expression: () throws -> R, throws errorMatcher: (any Error) throws -> Bool) -> any Error = #externalMacro(module: "TestingMacros", type: "RequireThrowsMacro")
@freestanding(expression) public macro require(processExitsWith expectedExitCondition: Int, _ comment: @autoclosure () -> Comment? = nil, sourceLocation: SourceLocation = #_sourceLocation, performing expression: @escaping @Sendable () async throws -> Void) -> Int = #externalMacro(module: "TestingMacros", type: "ExitTestRequireMacro")
@freestanding(expression) public macro require(_ condition: Bool, _ comment: @autoclosure () -> Comment? = nil, sourceLocation: SourceLocation = #_sourceLocation) = #externalMacro(module: "TestingMacros", type: "RequireMacro")
@freestanding(expression) public macro require<T>(_ optionalValue: T?, _ comment: @autoclosure () -> Comment? = nil, sourceLocation: SourceLocation = #_sourceLocation) -> T = #externalMacro(module: "TestingMacros", type: "RequireMacro")
@freestanding(expression) public macro require<T>(_ optionalValue: T, _ comment: @autoclosure () -> Comment? = nil, sourceLocation: SourceLocation = #_sourceLocation) -> T = #externalMacro(module: "TestingMacros", type: "NonOptionalRequireMacro")
// module: Foundation
import Swift
@freestanding(expression) public macro bundle() -> Bundle = #externalMacro(module: "FoundationMacros", type: "BundleMacro")
@freestanding(expression) public macro Expression<each Input, Output>(_ body: (repeat each Input) -> Output) -> Expression<repeat each Input, Output> = #externalMacro(module: "FoundationMacros", type: "ExpressionMacro")
@freestanding(expression) public macro Predicate<each Input>(_ body: (repeat each Input) -> Bool) -> Predicate<repeat each Input> = #externalMacro(module: "FoundationMacros", type: "PredicateMacro")
// module: SwiftUI
import Swift
@freestanding(declaration) public macro Preview(_ name: String? = nil, body: @escaping @MainActor () -> any View) = #externalMacro(module: "PreviewsMacros", type: "SwiftUIView")
@freestanding(declaration) public macro Preview<T>(_ name: String? = nil, arguments: [T], body: @escaping @MainActor (T) -> any View) = #externalMacro(module: "PreviewsMacros", type: "SwiftUIViewGroup_1")
// module: Playgrounds
import Swift
public typealias __PlaygroundsContentRecordAccessor = @convention(c) (UnsafeMutableRawPointer, UnsafeRawPointer, UnsafeRawPointer?, UnsafeRawPointer?) -> CBool
public typealias __PlaygroundsContentRecord = (kind: UInt32, reserved1: UInt32, accessor: __PlaygroundsContentRecordAccessor, context: UInt, reserved2: UInt)
public protocol __PlaygroundsContentRecordContainer {
  nonisolated static var __playgroundsContentRecord: __PlaygroundsContentRecord { get }
}
@freestanding(declaration) public macro Playground(_ name: String? = nil, body: @escaping @Sendable () async throws -> Void) = #externalMacro(module: "PlaygroundMacros", type: "Playground")
