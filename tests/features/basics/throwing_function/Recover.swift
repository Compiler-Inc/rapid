func outcome(_ n: Int) -> Int {
    do {
        return try checked(n)
    } catch CheckError.tooLow {
        return -1
    } catch {
        return -2
    }
}
