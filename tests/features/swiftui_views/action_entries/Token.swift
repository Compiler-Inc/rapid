import SwiftUI

public struct TokenAction: Sendable {
    private let isOffered: @MainActor @Sendable () async -> Bool
    private let request: @MainActor @Sendable (String) async throws -> String?

    public init(
        isOffered: @escaping @MainActor @Sendable () async -> Bool,
        request: @escaping @MainActor @Sendable (String) async throws -> String?
    ) {
        self.isOffered = isOffered
        self.request = request
    }

    @MainActor
    public func offered() async -> Bool {
        await isOffered()
    }

    @MainActor
    public func callAsFunction(nonce: String) async throws -> String? {
        try await request(nonce)
    }
}

public struct EditorAction: Sendable {
    private let make: @MainActor @Sendable (Target?) -> AnyView

    public init(_ make: @escaping @MainActor @Sendable (Target?) -> AnyView) {
        self.make = make
    }

    @MainActor
    public func callAsFunction(_ editing: Target?) -> AnyView {
        make(editing)
    }
}

extension EnvironmentValues {
    @Entry public var token: TokenAction?
    @Entry public var editor: EditorAction?
}
