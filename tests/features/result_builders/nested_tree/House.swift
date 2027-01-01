func house(floors: Int, garden: Bool) -> Tree {
    return branch("house") {
        for floor in 1...floors {
            branch("floor \(floor)") {
                "hall"
                if floor == 1 {
                    branch("kitchen") {
                        "stove"
                        Tree.leaf("sink", weight: 30)
                    }
                } else {
                    "bedroom"
                }
            }
        }
        if garden {
            branch("garden") {}
        }
    }
}
