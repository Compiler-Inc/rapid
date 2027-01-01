struct Thermometer {
    var celsius: Double
    var offset: Int8

    var fahrenheit: Double {
        get {
            return celsius * 9 / 5 + 32
        }
        set {
            celsius = (newValue - 32) * 5 / 9
        }
    }

    var reading: Int {
        get { Int(celsius) + Int(offset) }
        set(shown) { celsius = Double(shown - Int(offset)) }
    }
}
