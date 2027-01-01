struct Station {
    var name: String
    var inside: Thermometer
    var outside: Thermometer

    var both: (Double, Double) {
        get { (inside.fahrenheit, outside.fahrenheit) }
        set {
            inside.fahrenheit = newValue.0
            outside.fahrenheit = newValue.1
        }
    }
}

func warm(_ value: inout Double) {
    value += 18
}

func warmUp(_ station: inout Station) {
    warm(&station.inside.fahrenheit)
    station.outside.reading -= 40
}
