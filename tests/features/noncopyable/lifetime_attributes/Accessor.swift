struct Counter {
    var count: Int {
        @lifetime(borrow self) get { 1 }
    }
}
