# Icon source

`concepts.py` draws the SignalPirate icon as SVG. `jolly-patch` is the one in use. Two unused concepts are kept here as well: `signal-flag` and `hook-jack`. The palette at the top of the file uses the app's own UI colours.

To change the icon, edit `concepts.py` and run:

```text
python build.py jolly-patch
copy ico\jolly-patch.ico ..\signalpirate.ico
```

Then run `build.bat` in the project root to compile it into `SignalPirate.exe`.

`build.py` renders with the headless Microsoft Edge that ships with Windows, so it needs no extra Python packages. Sizes up to 32 px use the simplified `small` drawing, so the icon stays readable in the taskbar and title bar.
