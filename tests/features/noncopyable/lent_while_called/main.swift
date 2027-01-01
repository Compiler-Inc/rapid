lendOnePartGiveTheOther()
newValueForClosure()
twoNewValuesForClosure()
givenAwayAfterClosure()
overwrite(Reel(length: 40), with: Reel(length: 41)) { $0.show() }
func places() {
    var reel = Reel(length: 50)
    overwriteCallers(&reel, with: Reel(length: 51))
    var holder = Holder(content: Reel(length: 52))
    overwriteHolder(&holder, with: Reel(length: 53))
    let shelf = Shelf(Reel(length: 54))
    replace(on: shelf, with: Reel(length: 55))
    print("end of places")
}
places()
newValueBehindBranch(scrapFirst: true)
newValueBehindBranch(scrapFirst: false)
