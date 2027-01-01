// Each element of a tuple that nobody keeps ends before the next one is made.
func flat() { _ = (Parcel("a"), Parcel("b"), 1); print("flat") }
func called() { _ = (Parcel("a").same(), Parcel("b").weight); print("called") }

func throwing(late: Bool) {
    do { _ = try (deliver("a", late: false), deliver("b", late: late), deliver("c", late: false)) } catch { print(error) }
    print("throwing")
}

func generic<Item>(_ item: Item) { _ = (Shelf(item), Shelf(Parcel("a"))); print("generic") }

func oneOf() { _ = (Parcel("a"), Parcel("b")).0; print("oneOf") }
func declared() { let (_, y) = (Parcel("a"), Parcel("b")); print("declared", y.name) }

enum Box { case two(Parcel, Parcel), empty }
func boxed() { _ = Box.two(Parcel("a"), Parcel("b")); print("boxed") }

func checkAll() {
    flat()
    called()
    oneOf()
    declared()
    boxed()
    throwing(late: false)
    throwing(late: true)
    generic(3)
}
