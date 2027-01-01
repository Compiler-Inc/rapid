import SwiftUI

public struct OpenAction: Sendable {
    private let handler: @MainActor @Sendable (Target) -> Void

    public init(_ handler: @escaping @MainActor @Sendable (Target) -> Void) {
        self.handler = handler
    }

    @MainActor
    public func callAsFunction(_ target: Target) {
        handler(target)
    }
}

public struct CloseAction: Sendable {
    private let handler: @MainActor @Sendable () -> Void

    public init(_ handler: @escaping @MainActor @Sendable () -> Void) {
        self.handler = handler
    }

    @MainActor
    public func callAsFunction() {
        handler()
    }
}

public struct CoverAction: Sendable {
    private let handler: @MainActor @Sendable (Bool) -> Void

    public init(_ handler: @escaping @MainActor @Sendable (Bool) -> Void) {
        self.handler = handler
    }

    @MainActor
    public func callAsFunction(_ isCovered: Bool) {
        handler(isCovered)
    }
}

extension EnvironmentValues {
    @Entry public var open = OpenAction { _ in }
    @Entry public var close = CloseAction {}
    @Entry public var cover = CoverAction { _ in }
}

public extension View {
    /// The words of a comment stay out of the program.
    func covers(_ isCovered: Bool) -> some View {
        modifier(Covers(isCovered: isCovered))
    }
}

private struct Covers: ViewModifier {
    let isCovered: Bool
    @Environment(\.cover) private var cover

    func body(content: Content) -> some View {
        content
            .onChange(of: isCovered) { cover(isCovered) }
            .onDisappear { cover(false) }
    }
}
