@available(*, unavailable, message: "gone")
func gone() -> Int { 1 }

func useGone() -> Int {
    gone()
}
