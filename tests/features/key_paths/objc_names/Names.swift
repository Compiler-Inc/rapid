import Foundation

func plainNames() -> [AnyKeyPath] {
    return [
        \Vehicle.wheel, \Vehicle.wheel.radius, \Vehicle.wheel.label, \Vehicle.moving, \Vehicle.wheel.self.radius,
        \Vehicle.self, \Vehicle.wheel.self,
    ]
}

func optionalNames() -> [AnyKeyPath] {
    return [
        \Vehicle.towed, \Vehicle.towed?.wheel.radius, \Vehicle.towed!.wheel.label, \Vehicle.wheel.spare?.spare?.radius,
        \Vehicle.towed?.towed!.towed?.moving, \Vehicle.towed!.self,
    ]
}

func withoutNames() -> [AnyKeyPath] {
    return [
        \Vehicle.wheel.worn, \Vehicle.paint, \Vehicle.paint.coats, \Vehicle.size.long, \Vehicle.notes, \Vehicle.towed?.notes,
        \Vehicle.wheel.label.count, \Vehicle.slow,
    ]
}

func inheritedNames() -> [AnyKeyPath] {
    return Vehicle.inner() + [\Van.owner?.seats, \Van.owner?.towed?.speed, \Van.speed, \Van.towed?.fast, \Van.owner?.wheel.spare]
}

func libraryNames() -> [AnyKeyPath] {
    return [\Operation.isFinished, \OperationQueue.isSuspended, \OperationQueue.underlyingQueue, \Operation.name?.count]
}

func genericNames<T: Vehicle>(_ type: T.Type) -> [AnyKeyPath] {
    return [\T.wheel.radius, \T.towed?.towed, \T.paint.coats, \T.self]
}

func sorted(_ vehicles: [Vehicle]) -> [Any] {
    let order = NSSortDescriptor(keyPath: \Vehicle.wheel.radius, ascending: false)
    return (vehicles as NSArray).sortedArray(using: [order])
}
