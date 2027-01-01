import Foundation

func isBoolean(_ value: NSNumber) -> Bool {
    return CFGetTypeID(value) == CFBooleanGetTypeID()
}

func sameHash(_ value: NSNumber) -> Bool {
    let hash: CFHashCode = CFHash(value)
    return hash == CFHash(value)
}

func half(_ index: CFIndex) -> Int {
    let rest = index / 2
    return rest
}
