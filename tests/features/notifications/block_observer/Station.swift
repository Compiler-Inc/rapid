import Foundation

extension Notification.Name {
    static let trainArrived = Notification.Name("trainArrived")
    static let trainLeft = Notification.Name("trainLeft")
}

final class Station {
    let name: String
    let center: NotificationCenter

    init(name: String, center: NotificationCenter) {
        self.name = name
        self.center = center
    }

    func arrive(number: Int, late: Double) {
        center.post(name: .trainArrived, object: self, userInfo: ["number": number, "late": late, "station": name])
    }

    func leave() {
        center.post(name: .trainLeft, object: self)
    }
}
