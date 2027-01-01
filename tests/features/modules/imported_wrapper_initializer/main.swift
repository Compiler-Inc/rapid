import Settings

struct Settings {
    @Switch(inverted: true) var enabled = false
}
print(Settings().enabled)
