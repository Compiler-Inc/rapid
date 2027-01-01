struct Angle {
    var radians: Double
    var degrees: Double {
        @storageRestrictions(initializes: radians)
        init(new) { radians = new / 180 }
        get { return radians * 180 }
        set { radians = newValue / 180 }
    }
    init(degrees: Double) {
        self.degrees = degrees
        self.degrees = 0
    }
}
