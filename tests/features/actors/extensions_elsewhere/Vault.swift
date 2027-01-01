import Foundation

func onMain() -> Bool { pthread_main_np() != 0 }

protocol Kept: Actor {}

actor Vault: Kept {
    var coins = 3
    let owner = "ann"
}
