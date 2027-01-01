import Combine

protocol Model: ObservableObject where ObjectWillChangePublisher == ObservableObjectPublisher {
    associatedtype Input
    var title: String { get }
    func handle(_ input: Input)
}

protocol Plain: ObservableObject {
    func reset()
}

final class Label: Model {
    private(set) var title = ""
    func handle(_ input: String) {
        objectWillChange.send()
        title += input
    }
}
