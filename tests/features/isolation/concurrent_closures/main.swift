let screen = Screen()
print(await added(1), await screen.captured(8), await screen.plain())
print(await screen.sent(), await screen.converted(), await screen.kept())
