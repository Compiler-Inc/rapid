struct Heat {
    var celsius: Double

    var kelvin: Double {
        get { return celsius + 273.5 }
        set { celsius = newValue - 273.5 }
    }
}
