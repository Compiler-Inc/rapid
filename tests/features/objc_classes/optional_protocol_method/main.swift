let download = Download(name: "atlas", chunks: [40, 900, 25, 300])
let quiet = QuietObserver()
print(download.run(observer: quiet), quiet.started)
let full = FullObserver(limit: 80)
print(download.run(observer: full))
print(full.events)
let observers: [any DownloadObserver] = [quiet, full]
print(observers.map { $0.limit ?? -1 })
