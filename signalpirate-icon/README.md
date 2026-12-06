# SignalPirate icon

Three concepts, all in the app's own palette (navy cards, `#4fc3f7` slider blue, Spotify-Guard green).

| Concept | Idea |
|---|---|
| **Jolly Patch** (recommended) | Skull with an eye patch and a glowing blue "signal" eye, over crossed patch cables (plugs at both ends, one blue, one green) in place of crossbones |
| Signal Flag | An upright jack plug used as a flagpole, flying a level-meter flag with a skull on it |
| Hook Jack | A 1/4" jack plug bent into a pirate's hook |

Open `preview.html` (or `preview.png`) to compare them at full size, 64–16 px, and on dark/light title bars.

## Files

- `ico/<concept>.ico`: Windows icon with 16, 20, 24, 32, 40, 48, 64, 128 and 256 px. Sizes up to 32 px use a simplified drawing with a bigger skull, thicker lines and fewer details, so the icon stays readable in the taskbar and title bar.
- `svg/<concept>.svg`: the master artwork. `svg/<concept>-small.svg` is the simplified version for small sizes.
- `png/<concept>/`: PNGs from 16 to 1024 px, for a README, website, installer or store listing.

## Using it

```text
PyInstaller:   pyinstaller --icon ico/jolly-patch.ico ...
Qt (PySide):   app.setWindowIcon(QIcon("jolly-patch.ico"))
Tkinter:       root.iconbitmap("jolly-patch.ico")
.NET (csproj): <ApplicationIcon>jolly-patch.ico</ApplicationIcon>
```

Python apps on Windows: if the taskbar still shows the Python icon, call this before creating the window:

```python
import ctypes
ctypes.windll.shell32.SetCurrentProcessExplicitAppUserModelID("SignalPirate")
```

## Changing it

The artwork is generated from code, so you can change colours, angles or sizes in `concepts.py`. The palette is at the top of the file. Then run:

```text
python build.py                # every concept
python build.py jolly-patch    # just one
```

`build.py` renders with the headless Microsoft Edge that ships with Windows, so it needs no extra Python packages.
