let p = Page(model: Model(), acts: Acts(close: { log.append("close") }, main: { log.append("main") }, send: { log.append("send") }))
p.body(true); p.body(false); print(log)
