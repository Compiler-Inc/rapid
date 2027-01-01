final class Bank: Vault { func third() -> some Sealed { first().sealedAgain() }; func fourth() -> some Sealed { sealed(super.first()) } }
func run() { print(Vault().first().inside, Vault.second().inside, Bank().third().inside, Bank().fourth().inside, Bank().first().mark()) }
