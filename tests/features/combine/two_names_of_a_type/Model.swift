import Combine
import Foundation
import SwiftUI

/// Foundation and SwiftUI have aliases of the same names as these types of Combine.
@MainActor final class Model: ObservableObject {
    @Published var name = "a"
    @Published var count: Int = 1
    let change: Published<Int>.Publisher?
    init() { change = nil }
}

func changes(of model: some ObservableObject) -> String { "\(type(of: model))" }
