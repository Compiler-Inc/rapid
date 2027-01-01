func handle(_ page: Int) -> String {
    do {
        return try load(page)
    } catch NetworkFailure.status(404) {
        return "not found"
    } catch NetworkFailure.status(let code) where code >= 500 {
        return "server \(code)"
    } catch NetworkFailure.status(let code) {
        return "status \(code)"
    } catch let NetworkFailure.timeout(seconds, host) {
        return "timeout \(seconds) \(host)"
    } catch let failure as FormatFailure {
        return "line \(failure.line): \(failure.reason)"
    } catch is NetworkFailure {
        return "network"
    } catch {
        return "unexpected"
    }
}

func onlyOffline(_ page: Int) throws -> String {
    do {
        return try load(page)
    } catch NetworkFailure.offline, NetworkFailure.status(503) {
        return "try later"
    }
}
